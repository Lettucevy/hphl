/* latency.c — RT-006: Profiler e tracing de latência em tempo real.
 * Medição de contagem, min, max, avg, percentis (p50, p90, p99) e monitoramento de deadlines.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#define HPHL_LATENCY_MAX_PROFILERS 64
#define HPHL_LATENCY_RING_SIZE 1024

/* Declaração de hphl_now_ns implementado em core.c */
int64_t hphl_now_ns(void);

typedef struct HphlLatencyProfiler {
    char name[64];
    int in_use;
    int64_t count;
    int64_t total_ns;
    int64_t min_ns;
    int64_t max_ns;
    int64_t deadline_ns;
    int64_t deadlines_exceeded;
    int64_t samples[HPHL_LATENCY_RING_SIZE];
    int ring_idx;
    int ring_count;
} HphlLatencyProfiler;

static HphlLatencyProfiler hphl_latency_profilers[HPHL_LATENCY_MAX_PROFILERS];

#ifdef _WIN32
static CRITICAL_SECTION hphl_latency_cs;
static int hphl_latency_cs_init = 0;
static inline void hphl_latency_lock(void) {
    if (!hphl_latency_cs_init) {
        InitializeCriticalSection(&hphl_latency_cs);
        hphl_latency_cs_init = 1;
    }
    EnterCriticalSection(&hphl_latency_cs);
}
static inline void hphl_latency_unlock(void) {
    LeaveCriticalSection(&hphl_latency_cs);
}
#else
static pthread_mutex_t hphl_latency_mutex = PTHREAD_MUTEX_INITIALIZER;
static inline void hphl_latency_lock(void) { pthread_mutex_lock(&hphl_latency_mutex); }
static inline void hphl_latency_unlock(void) { pthread_mutex_unlock(&hphl_latency_mutex); }
#endif

static HphlLatencyProfiler* hphl_get_or_create_profiler(const char* name) {
    if (!name || !*name) name = "default";
    for (int i = 0; i < HPHL_LATENCY_MAX_PROFILERS; i++) {
        if (hphl_latency_profilers[i].in_use && strcmp(hphl_latency_profilers[i].name, name) == 0) {
            return &hphl_latency_profilers[i];
        }
    }
    for (int i = 0; i < HPHL_LATENCY_MAX_PROFILERS; i++) {
        if (!hphl_latency_profilers[i].in_use) {
            hphl_latency_profilers[i].in_use = 1;
            strncpy(hphl_latency_profilers[i].name, name, 63);
            hphl_latency_profilers[i].name[63] = 0;
            hphl_latency_profilers[i].count = 0;
            hphl_latency_profilers[i].total_ns = 0;
            hphl_latency_profilers[i].min_ns = -1;
            hphl_latency_profilers[i].max_ns = 0;
            hphl_latency_profilers[i].deadline_ns = 0;
            hphl_latency_profilers[i].deadlines_exceeded = 0;
            hphl_latency_profilers[i].ring_idx = 0;
            hphl_latency_profilers[i].ring_count = 0;
            return &hphl_latency_profilers[i];
        }
    }
    return &hphl_latency_profilers[0];
}

int64_t hphl_latency_start(void) {
    return hphl_now_ns();
}

int64_t hphl_latency_record(const char* name, int64_t start_ns) {
    int64_t end_ns = hphl_now_ns();
    int64_t elapsed = end_ns - start_ns;
    if (elapsed < 0) elapsed = 0;

    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    p->count++;
    p->total_ns += elapsed;
    if (p->min_ns < 0 || elapsed < p->min_ns) p->min_ns = elapsed;
    if (elapsed > p->max_ns) p->max_ns = elapsed;
    if (p->deadline_ns > 0 && elapsed > p->deadline_ns) p->deadlines_exceeded++;

    p->samples[p->ring_idx] = elapsed;
    p->ring_idx = (p->ring_idx + 1) % HPHL_LATENCY_RING_SIZE;
    if (p->ring_count < HPHL_LATENCY_RING_SIZE) p->ring_count++;
    hphl_latency_unlock();

    return elapsed;
}

void hphl_latency_set_deadline(const char* name, int64_t deadline_ns) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    p->deadline_ns = deadline_ns;
    hphl_latency_unlock();
}

int64_t hphl_latency_count(const char* name) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    int64_t res = p->count;
    hphl_latency_unlock();
    return res;
}

int64_t hphl_latency_min_ns(const char* name) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    int64_t res = p->min_ns < 0 ? 0 : p->min_ns;
    hphl_latency_unlock();
    return res;
}

int64_t hphl_latency_max_ns(const char* name) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    int64_t res = p->max_ns;
    hphl_latency_unlock();
    return res;
}

int64_t hphl_latency_avg_ns(const char* name) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    int64_t res = p->count > 0 ? (p->total_ns / p->count) : 0;
    hphl_latency_unlock();
    return res;
}

int64_t hphl_latency_deadlines_exceeded(const char* name) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    int64_t res = p->deadlines_exceeded;
    hphl_latency_unlock();
    return res;
}

static int hphl_cmp_latency_i64(const void* a, const void* b) {
    int64_t ia = *(const int64_t*)a;
    int64_t ib = *(const int64_t*)b;
    if (ia < ib) return -1;
    if (ia > ib) return 1;
    return 0;
}

static int64_t hphl_latency_percentile(const char* name, double pct) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    if (p->ring_count <= 0) {
        hphl_latency_unlock();
        return 0;
    }
    int n = p->ring_count;
    int64_t sorted[HPHL_LATENCY_RING_SIZE];
    memcpy(sorted, p->samples, n * sizeof(int64_t));
    qsort(sorted, (size_t)n, sizeof(int64_t), hphl_cmp_latency_i64);
    int idx = (int)(pct * (n - 1));
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    int64_t res = sorted[idx];
    hphl_latency_unlock();
    return res;
}

int64_t hphl_latency_p50_ns(const char* name) {
    return hphl_latency_percentile(name, 0.50);
}

int64_t hphl_latency_p90_ns(const char* name) {
    return hphl_latency_percentile(name, 0.90);
}

int64_t hphl_latency_p99_ns(const char* name) {
    return hphl_latency_percentile(name, 0.99);
}

void hphl_latency_reset(const char* name) {
    hphl_latency_lock();
    HphlLatencyProfiler* p = hphl_get_or_create_profiler(name);
    p->count = 0;
    p->total_ns = 0;
    p->min_ns = -1;
    p->max_ns = 0;
    p->deadlines_exceeded = 0;
    p->ring_idx = 0;
    p->ring_count = 0;
    hphl_latency_unlock();
}
