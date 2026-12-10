// 06b_gc_retained.cpp — mirror of 06b_gc_retained.hphl (GCC/Clang -O3).
#include <chrono>
#include <cstdio>
#include <vector>
#include <algorithm>

struct Particle {
    double x, y, z, vx, vy, vz;
    Particle(double x_, double y_, double z_, double vx_, double vy_, double vz_)
        : x(x_), y(y_), z(z_), vx(vx_), vy(vy_), vz(vz_) {}
    void Step() {
        vy -= 0.1;
        x += vx; y += vy; z += vz;
        if (x < -100.0) { x = -100.0; vx = 0.0 - (vx * 0.9); }
        if (x > 100.0)  { x = 100.0;  vx = 0.0 - (vx * 0.9); }
        if (y < -100.0) { y = -100.0; vy = 0.0 - (vy * 0.9); }
        if (y > 100.0)  { y = 100.0;  vy = 0.0 - (vy * 0.9); }
        if (z < -100.0) { z = -100.0; vz = 0.0 - (vz * 0.9); }
        if (z > 100.0)  { z = 100.0;  vz = 0.0 - (vz * 0.9); }
    }
};

static long long seed = 12345;
static int NextRand() {
    seed = (seed * 1103515245 + 12345) & 2147483647;
    return (int)seed;
}

static void Report(const char* phase, std::vector<long long>& s, long long csum) {
    std::sort(s.begin(), s.end());
    long long n = (long long)s.size();
    long long p50 = s[(50 * n) / 100];
    long long p95 = s[(95 * n) / 100];
    long long p99 = s[(99 * n) / 100];
    long long missed = 0, h1 = 0, h2 = 0, h3 = 0, h4 = 0, h5 = 0;
    for (long long v : s) {
        if (v > 16666) missed++;
        if (v < 1000) h1++;
        else if (v < 4000) h2++;
        else if (v < 8000) h3++;
        else if (v <= 16666) h4++;
        else h5++;
    }
    std::printf("phase=%s frames=%lld\n", phase, n);
    std::printf("min_us=%lld p50_us=%lld p95_us=%lld p99_us=%lld max_us=%lld missed_16ms=%lld\n",
        s.front(), p50, p95, p99, s.back(), missed);
    std::printf("hist(<1ms,1-4ms,4-8ms,8-16.6ms,>16.6ms)=%lld,%lld,%lld,%lld,%lld\n",
        h1, h2, h3, h4, h5);
    std::printf("checksum=%lld\n", csum);
}

int main() {
    const int frames = 600, warmup = 60, perFrame = 5000, worldN = 2000;

    std::vector<Particle*> world;
    world.reserve(worldN);
    for (int i = 0; i < worldN; i++) {
        double rx = (NextRand() % 200 - 100) * 1.0;
        double ry = (NextRand() % 200 - 100) * 1.0;
        double rz = (NextRand() % 200 - 100) * 1.0;
        double rv = (NextRand() % 20 - 10) * 0.1;
        world.push_back(new Particle(rx, ry, rz, rv, rv, rv));
    }

    // Phase B
    std::vector<Particle*> pool;
    pool.reserve(perFrame);
    for (int i = 0; i < perFrame; i++) {
        double rx = (NextRand() % 200 - 100) * 1.0;
        double ry = (NextRand() % 200 - 100) * 1.0;
        double rz = (NextRand() % 200 - 100) * 1.0;
        double rv = (NextRand() % 20 - 10) * 0.1;
        pool.push_back(new Particle(rx, ry, rz, rv, rv, rv));
    }
    std::vector<long long> sB;
    sB.reserve(frames);
    long long csumB = 0;
    for (int f = 0; f < warmup + frames; f++) {
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < perFrame; i++) {
            pool[i]->Step();
            csumB = (csumB + (long long)(pool[i]->x * 1000.0)) % 1000000007LL;
        }
        for (int i = 0; i < worldN; i++) world[i]->Step();
        auto t1 = std::chrono::steady_clock::now();
        if (f >= warmup)
            sB.push_back(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    }
    Report("steady_reuse", sB, csumB);

    // Phase A2
    std::vector<Particle*> acc;
    acc.reserve((size_t)(warmup + frames) * perFrame);
    std::vector<long long> sA2;
    sA2.reserve(frames);
    long long csumA2 = 0;
    for (int f = 0; f < warmup + frames; f++) {
        auto t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < perFrame; i++) {
            double rx = (NextRand() % 200 - 100) * 1.0;
            double ry = (NextRand() % 200 - 100) * 1.0;
            double rz = (NextRand() % 200 - 100) * 1.0;
            double rv = (NextRand() % 20 - 10) * 0.1;
            acc.push_back(new Particle(rx, ry, rz, rv, rv, rv));
        }
        size_t base = (size_t)f * perFrame;
        for (int i = 0; i < perFrame; i++) {
            acc[base + i]->Step();
            csumA2 = (csumA2 + (long long)(acc[base + i]->x * 1000.0)) % 1000000007LL;
        }
        for (int i = 0; i < worldN; i++) world[i]->Step();
        auto t1 = std::chrono::steady_clock::now();
        if (f >= warmup)
            sA2.push_back(std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    }
    Report("accumulate", sA2, csumA2);
    return 0;
}
