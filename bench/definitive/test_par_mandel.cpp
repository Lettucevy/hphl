#include <cstdio>
#include <chrono>
#include <omp.h>

int main() {
    int width = 1200;
    int height = 1200;
    int maxIter = 200;

    double x0 = -2.0;
    double x1 = 0.5;
    double y0 = -1.25;
    double y1 = 1.25;

    double dx = (x1 - x0) / (width * 1.0);
    double dy = (y1 - y0) / (height * 1.0);

    long long totalIter = 0;

    auto t0 = std::chrono::high_resolution_clock::now();

    #pragma omp parallel for reduction(+:totalIter) schedule(dynamic, 1)
    for (int py = 0; py < height; py++) {
        double ci = y0 + py * dy;
        long long rowIter = 0;
        for (int px = 0; px < width; px++) {
            double cr = x0 + px * dx;

            double zr = 0.0;
            double zi = 0.0;
            int iter = 0;

            while (iter < maxIter) {
                double zr2 = zr * zr;
                double zi2 = zi * zi;
                if (zr2 + zi2 > 4.0) {
                    break;
                }
                double newZi = 2.0 * zr * zi + ci;
                zr = zr2 - zi2 + cr;
                zi = newZi;
                iter++;
            }
            rowIter += iter;
        }
        totalIter += rowIter;
    }

    auto t1 = std::chrono::high_resolution_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();

    std::printf("Checksum: %lld\n", totalIter);
    std::printf("Time: %lld ms\n", (long long)ms);
    return 0;
}
