/* =========================================================================
 * HP-HL Runtime — Generational, Multi-Thread Cooperative, Incremental GC
 *
 * RoadToV2Definitive Bloco 1B (GC-001 .. GC-006):
 *  - GC-001: Minor GC verdadeiramente geracional O(young + remembered):
 *            nunca limpa/traça OLD; pára ao encontrar HPHL_HDR_GEN_BIT;
 *            mantém old no remembered set enquanto ainda aponta para young.
 *  - GC-002: Safepoints cooperativos + STW multi-thread real (Win32/POSIX),
 *            HphlThreadRoots alocado no heap (FLS/pthread_key p/ saída),
 *            spill de registradores via setjmp + scan de stack/roots de
 *            todas as threads + flush de todos os TLAB batches/rem_bufs.
 *  - GC-003: Page-set hash dinâmico (>1 GB sem loop infinito), class_desc
 *            dinâmica, write barrier thread-safe via CAS + TLS rem_buf,
 *            log via HPHL_GC_LOG_FILE (sem editor_pacing.log), hphl_fast_zero
 *            limpo, remoção de gc_map/gc_set/gc_old_arena mortos.
 *  - GC-004: Unregister O(1) via tombstone HPHL_HDR_DEAD_BIT (elimina scan
 *            linear O(N) em shared_release / list_grow / map_grow).
 *  - GC-005: Major GC incremental tri-color com frame-pacing em microssegundos
 *            (hphl_gc_step_us(budget_us): IDLE -> MARKING -> REMARK -> SWEEPING).
 *  - GC-006: Pool compartilhado de TLAB reciclados, thread auxiliar de fundo
 *            para pré-zeragem de TLABs (salta hphl_fast_zero no bump) e
 *            free() concorrente de blocos mortos fora do STW, além de
 *            paridade POSIX pthread no pool paralelo de mark/sweep.
 * ========================================================================= */

#include <setjmp.h>
#ifndef _WIN32
#include <pthread.h>
#include <unistd.h>
#include <sched.h>
#include <sys/mman.h>
#endif

/* =========================================================================
 * 1. Constantes de TLAB, Bins e Header (ABI 200 — 8B: [hdr] em p[-1])
 *    Flags/máscaras canônicas definidas em runtime_api.h.
 * ========================================================================= */
#define HPHL_TC_BIN_MAX     12            /* bins totais (8B hdr + payload): 16..32768 */
#define HPHL_TC_BIN_MAX_SZ  32768
#define HPHL_TLAB_SIZE      (1024 * 1024) /* 1 MiB por buffer de thread (2x menos refills em 20 workers!) */
#define HPHL_TLAB_MAX_OBJ   HPHL_TC_BIN_MAX_SZ
#define HPHL_TLAB_BATCH     256           /* 4x menos contenção no hphl_gc_lock() sob streaming multi-core! */
#define GC_TLS_REM_BUF_CAP  256
#define GC_TLS_CARD_BUF_CAP 256
#define GC_LARGE_CARD_OBJ_THRESH 4096
#define GC_LARGE_CARD_SHIFT 7             /* 128 bytes = 16 slots por card */
#define GC_LARGE_CARD_SLOTS 16
#define GC_INC_SLICE_SLOTS  256           /* max slots por checagem de deadline no mark incremental */
#define GC_ROOT_INIT        4096
#define GC_MARK_INIT        64
#define GC_INIT_CAP         64
#define GC_PROMO_AGE        2
#define GC_MINOR_THRESHOLD  32
#define GC_ALLOC_YOUNG_DEFAULT 262144

typedef struct HphlTLAB {
    uintptr_t cursor;
    uintptr_t limit;
    HphlArenaBlock* block;
    int prezeroed; /* 1 se o bloco atual veio pré-zerado da thread auxiliar */
    size_t batch_count;
    void* batch[HPHL_TLAB_BATCH];
    unsigned long long* free_head[HPHL_TC_BIN_MAX];
} HphlTLAB;

typedef enum {
    HPHL_GC_RUNNING = 0, /* executando código gerenciado; deve parar em safepoint */
    HPHL_GC_NATIVE  = 1, /* bloqueado em OS/FFI/wait; seguro para STW */
    HPHL_GC_PARKED  = 2, /* parado na barreira STW */
    HPHL_GC_EXITED  = 3, /* thread encerrada */
    HPHL_GC_IDLE    = 4  /* worker ocioso sem tarefa ativa: seguro p/ STW e 0 stack scan */
} HphlGcThreadState;

typedef struct GcTlsCardRec {
    void* obj;
    size_t card_idx;
} GcTlsCardRec;

typedef struct HphlThreadRoots {
    void** roots;
    size_t count;
    size_t cap;
    size_t* mark_stack;
    size_t mark_count;
    size_t mark_cap;
    HphlTLAB tlab;
    void* stack_base;
    void* safe_sp;
    volatile int gc_state;
    int gc_lock_depth;
    void* rem_buf[GC_TLS_REM_BUF_CAP];
    size_t rem_count;
    GcTlsCardRec card_buf[GC_TLS_CARD_BUF_CAP];
    size_t card_count;
    struct HphlThreadRoots* next;
} HphlThreadRoots;

static HPHL_THREAD_LOCAL HphlThreadRoots* hphl_tls_tr = NULL;
static HphlThreadRoots* hphl_all_thread_roots = NULL;
static volatile long gc_thread_count = 0;

/* =========================================================================
 * 2. Primitivas de Sincronização (Hierarquia: hphl_gc_cs -> gc_stw_cs / gc_bg_cs)
 * ========================================================================= */
#define gc_stw_requested hphl_gc_stw_flag
static int gc_stw_depth = 0;
static HphlThreadRoots* gc_stw_owner = NULL;
static volatile int gc_is_shutting_down = 0;
#ifdef _WIN32
static int gc_stw_saved_prio = THREAD_PRIORITY_NORMAL;
static int gc_stw_boosted_prio = 0;
#endif

#ifdef _WIN32
static CRITICAL_SECTION hphl_gc_cs;
static CRITICAL_SECTION gc_stw_cs;
static CONDITION_VARIABLE gc_stw_cv_parked;
static CONDITION_VARIABLE gc_stw_cv_resume;
static CRITICAL_SECTION gc_bg_cs;
static CONDITION_VARIABLE gc_bg_cv;
static volatile long gc_locks_inited = 0;
static DWORD gc_fls_key = FLS_OUT_OF_INDEXES;

static void WINAPI hphl_fls_thread_exit_cb(PVOID lpFlsData) {
    HphlThreadRoots* tr = (HphlThreadRoots*)lpFlsData;
    if (!tr || __atomic_load_n(&gc_is_shutting_down, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&tr->gc_state, HPHL_GC_EXITED, __ATOMIC_RELEASE);
    if (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
        EnterCriticalSection(&gc_stw_cs);
        WakeAllConditionVariable(&gc_stw_cv_parked);
        LeaveCriticalSection(&gc_stw_cs);
    }
}

static inline void gc_init_locks_once(void) {
    if (__builtin_expect(__atomic_load_n(&gc_locks_inited, __ATOMIC_ACQUIRE) != 0, 1)) return;
    static volatile long spin = 0;
    while (_InterlockedCompareExchange(&spin, 1, 0) != 0) { YieldProcessor(); }
    if (gc_locks_inited == 0) {
        InitializeCriticalSection(&hphl_gc_cs);
        InitializeCriticalSection(&gc_stw_cs);
        InitializeConditionVariable(&gc_stw_cv_parked);
        InitializeConditionVariable(&gc_stw_cv_resume);
        InitializeCriticalSection(&gc_bg_cs);
        InitializeConditionVariable(&gc_bg_cv);
        gc_fls_key = FlsAlloc(hphl_fls_thread_exit_cb);
        __atomic_store_n(&gc_locks_inited, 1, __ATOMIC_RELEASE);
    }
    _InterlockedExchange(&spin, 0);
}

static inline int gc_raw_trylock(void) { return TryEnterCriticalSection(&hphl_gc_cs) ? 1 : 0; }
static inline void gc_raw_lock(void)   { EnterCriticalSection(&hphl_gc_cs); }
static inline void gc_raw_unlock(void) { LeaveCriticalSection(&hphl_gc_cs); }
static inline void gc_stw_lock(void)   { EnterCriticalSection(&gc_stw_cs); }
static inline void gc_stw_unlock(void) { LeaveCriticalSection(&gc_stw_cs); }
static inline void gc_stw_wake_parked(void) { WakeAllConditionVariable(&gc_stw_cv_parked); }
static inline void gc_stw_wake_resume(void) { WakeAllConditionVariable(&gc_stw_cv_resume); }
static inline void gc_stw_wait_parked_ms(int ms) { SleepConditionVariableCS(&gc_stw_cv_parked, &gc_stw_cs, (DWORD)ms); }
static inline void gc_stw_wait_resume(void) { SleepConditionVariableCS(&gc_stw_cv_resume, &gc_stw_cs, INFINITE); }
static inline void gc_bg_lock(void)    { EnterCriticalSection(&gc_bg_cs); }
static inline void gc_bg_unlock(void)  { LeaveCriticalSection(&gc_bg_cs); }
static inline void gc_bg_wake(void)    { WakeConditionVariable(&gc_bg_cv); }
static inline void gc_bg_wait(void)    { SleepConditionVariableCS(&gc_bg_cv, &gc_bg_cs, INFINITE); }
static inline void gc_cpu_pause(void)  { YieldProcessor(); }
static inline int  gc_num_cpus(void)   { SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors; }
#else
static pthread_mutex_t hphl_gc_mutex;
static pthread_mutex_t gc_stw_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  gc_stw_cv_parked = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  gc_stw_cv_resume = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t gc_bg_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  gc_bg_cv = PTHREAD_COND_INITIALIZER;
static pthread_once_t  gc_locks_once = PTHREAD_ONCE_INIT;
static pthread_key_t   gc_tls_key;

static void hphl_pthread_exit_cb(void* arg) {
    HphlThreadRoots* tr = (HphlThreadRoots*)arg;
    if (!tr || __atomic_load_n(&gc_is_shutting_down, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&tr->gc_state, HPHL_GC_EXITED, __ATOMIC_RELEASE);
    if (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&gc_stw_mtx);
        pthread_cond_broadcast(&gc_stw_cv_parked);
        pthread_mutex_unlock(&gc_stw_mtx);
    }
}

static void gc_init_locks_impl(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&hphl_gc_mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    pthread_key_create(&gc_tls_key, hphl_pthread_exit_cb);
}
static inline void gc_init_locks_once(void) { pthread_once(&gc_locks_once, gc_init_locks_impl); }
static inline int gc_raw_trylock(void) { return pthread_mutex_trylock(&hphl_gc_mutex) == 0 ? 1 : 0; }
static inline void gc_raw_lock(void)   { pthread_mutex_lock(&hphl_gc_mutex); }
static inline void gc_raw_unlock(void) { pthread_mutex_unlock(&hphl_gc_mutex); }
static inline void gc_stw_lock(void)   { pthread_mutex_lock(&gc_stw_mtx); }
static inline void gc_stw_unlock(void) { pthread_mutex_unlock(&gc_stw_mtx); }
static inline void gc_stw_wake_parked(void) { pthread_cond_broadcast(&gc_stw_cv_parked); }
static inline void gc_stw_wake_resume(void) { pthread_cond_broadcast(&gc_stw_cv_resume); }
static inline void gc_stw_wait_parked_ms(int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += (long)ms * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(&gc_stw_cv_parked, &gc_stw_mtx, &ts);
}
static inline void gc_stw_wait_resume(void) { pthread_cond_wait(&gc_stw_cv_resume, &gc_stw_mtx); }
static inline void gc_bg_lock(void)    { pthread_mutex_lock(&gc_bg_mtx); }
static inline void gc_bg_unlock(void)  { pthread_mutex_unlock(&gc_bg_mtx); }
static inline void gc_bg_wake(void)    { pthread_cond_signal(&gc_bg_cv); }
static inline void gc_bg_wait(void)    { pthread_cond_wait(&gc_bg_cv, &gc_bg_mtx); }
static inline void gc_cpu_pause(void)  {
#if defined(__x86_64__) || defined(__i386__)
    __asm__ volatile ("pause" ::: "memory");
#else
    sched_yield();
#endif
}
static inline int gc_num_cpus(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0) ? (int)n : 4;
}
#endif

typedef struct { uintptr_t regs[8]; } GcSavedRegs;
static inline void* gc_capture_sp_and_regs(GcSavedRegs* out) {
#if defined(__x86_64__) || defined(_M_X64)
    __asm__ volatile (
        "movq %%rbx, 0(%0)\n\t"
        "movq %%rbp, 8(%0)\n\t"
        "movq %%rsi, 16(%0)\n\t"
        "movq %%rdi, 24(%0)\n\t"
        "movq %%r12, 32(%0)\n\t"
        "movq %%r13, 40(%0)\n\t"
        "movq %%r14, 48(%0)\n\t"
        "movq %%r15, 56(%0)\n\t"
        : : "r"(out) : "memory"
    );
    return (void*)out;
#else
    jmp_buf jb;
    (void)setjmp(jb);
    (void)out;
    return (void*)&jb;
#endif
}

static void hphl_gc_lock(void) {
    gc_init_locks_once();
    HphlThreadRoots* tr = hphl_tls_tr;
    if (tr) {
        if (tr->gc_lock_depth > 0) {
            tr->gc_lock_depth++;
            return;
        }
        /* Fast path sem contenção: se adquirimos imediatamente, nenhum STW está ativo. */
        if (__builtin_expect(gc_raw_trylock(), 1)) {
            tr->gc_lock_depth = 1;
            return;
        }
        /* Contenção: derrama registradores e entra em NATIVE para não travar STW. */
        GcSavedRegs regs;
        tr->safe_sp = gc_capture_sp_and_regs(&regs);
        int prev = __atomic_exchange_n(&tr->gc_state, HPHL_GC_NATIVE, __ATOMIC_ACQ_REL);
        if (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
            gc_stw_lock();
            gc_stw_wake_parked();
            gc_stw_unlock();
        }
        gc_raw_lock();
        __atomic_store_n(&tr->gc_state,
                         prev == HPHL_GC_NATIVE ? HPHL_GC_NATIVE : HPHL_GC_RUNNING,
                         __ATOMIC_RELEASE);
        tr->gc_lock_depth = 1;
        return;
    }
    gc_raw_lock();
}

static void hphl_gc_unlock(void) {
    HphlThreadRoots* tr = hphl_tls_tr;
    if (tr) {
        if (tr->gc_lock_depth > 1) {
            tr->gc_lock_depth--;
            return;
        }
        tr->gc_lock_depth = 0;
    }
    gc_raw_unlock();
}

static void* hphl_get_stack_base(void) {
#if defined(_WIN32)
    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();
    return tib ? tib->StackBase : NULL;
#elif defined(__linux__)
    pthread_attr_t attr;
    void* addr = NULL;
    size_t sz = 0;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        if (pthread_attr_getstack(&attr, &addr, &sz) == 0 && addr) {
            pthread_attr_destroy(&attr);
            return (char*)addr + sz;
        }
        pthread_attr_destroy(&attr);
    }
    return NULL;
#else
    return NULL;
#endif
}

static void hphl_gc_safepoint_poll_slow(void);

static HphlThreadRoots* hphl_get_thread_roots_slow(void) {
    gc_init_locks_once();
    hphl_gc_safepoint_hook = hphl_gc_safepoint_poll_slow;
    HphlThreadRoots* tr = (HphlThreadRoots*)calloc(1, sizeof(HphlThreadRoots));
    if (!tr) { hphl_panic("gc_thread_roots: sem memoria"); return NULL; }
    tr->cap = GC_ROOT_INIT;
    tr->roots = (void**)malloc(GC_ROOT_INIT * sizeof(void*));
    tr->mark_cap = GC_MARK_INIT;
    tr->mark_stack = (size_t*)malloc(GC_MARK_INIT * sizeof(size_t));
    if (!tr->roots || !tr->mark_stack) { hphl_panic("gc_thread_roots: sem memoria"); return NULL; }
    tr->stack_base = hphl_get_stack_base();
    tr->gc_state = HPHL_GC_PARKED;

    gc_stw_lock();
    tr->next = hphl_all_thread_roots;
    __atomic_store_n(&hphl_all_thread_roots, tr, __ATOMIC_RELEASE);
    __atomic_fetch_add(&gc_thread_count, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
        gc_stw_wait_resume();
    }
    __atomic_store_n(&tr->gc_state, HPHL_GC_RUNNING, __ATOMIC_RELEASE);
    gc_stw_unlock();

    hphl_tls_tr = tr;
#ifdef _WIN32
    if (gc_fls_key != FLS_OUT_OF_INDEXES) FlsSetValue(gc_fls_key, tr);
#else
    pthread_setspecific(gc_tls_key, tr);
#endif
    return tr;
}

static inline HphlThreadRoots* hphl_get_thread_roots(void) {
    HphlThreadRoots* tr = hphl_tls_tr;
    if (__builtin_expect(tr != NULL, 1)) return tr;
    return hphl_get_thread_roots_slow();
}

static void hphl_gc_safepoint_poll_slow(void) {
    HphlThreadRoots* tr = hphl_tls_tr;
    if (!tr) return;
    if (tr->gc_lock_depth > 0 || gc_stw_owner == tr) return;
    GcSavedRegs regs;
    tr->safe_sp = gc_capture_sp_and_regs(&regs);
    gc_stw_lock();
    if (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&tr->gc_state, HPHL_GC_PARKED, __ATOMIC_RELEASE);
        gc_stw_wake_parked();
        while (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
            gc_stw_wait_resume();
        }
        __atomic_store_n(&tr->gc_state, HPHL_GC_RUNNING, __ATOMIC_RELEASE);
    }
    gc_stw_unlock();
}

void hphl_gc_safepoint_poll(void) {
    if (__builtin_expect(__atomic_load_n(&gc_stw_requested, __ATOMIC_RELAXED) != 0, 0)) {
        hphl_gc_safepoint_poll_slow();
    }
}

void hphl_gc_enter_native(void) {
    HphlThreadRoots* tr = hphl_tls_tr;
    if (!tr) return;
    if (tr->gc_lock_depth > 0 || gc_stw_owner == tr) return;
    if (__atomic_load_n(&tr->gc_state, __ATOMIC_RELAXED) == HPHL_GC_NATIVE) return;
    GcSavedRegs regs;
    tr->safe_sp = gc_capture_sp_and_regs(&regs);
    __atomic_store_n(&tr->gc_state, HPHL_GC_NATIVE, __ATOMIC_SEQ_CST);
    if (__builtin_expect(__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE) != 0, 0)) {
        gc_stw_lock();
        gc_stw_wake_parked();
        gc_stw_unlock();
    }
}

void hphl_gc_leave_native(void) {
    HphlThreadRoots* tr = hphl_tls_tr;
    if (!tr) return;
    if (tr->gc_lock_depth > 0 || gc_stw_owner == tr) return;
    if (__builtin_expect(__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE) == 0, 1)) {
        __atomic_store_n(&tr->gc_state, HPHL_GC_RUNNING, __ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE) == 0, 1)) {
            return;
        }
    }
    /* STW em andamento: estaciona até gc_stw_requested voltar a 0. */
    gc_stw_lock();
    __atomic_store_n(&tr->gc_state, HPHL_GC_PARKED, __ATOMIC_RELEASE);
    gc_stw_wake_parked();
    while (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
        gc_stw_wait_resume();
    }
    __atomic_store_n(&tr->gc_state, HPHL_GC_RUNNING, __ATOMIC_RELEASE);
    gc_stw_unlock();
}

void hphl_gc_enter_idle(void) {
    HphlThreadRoots* tr = hphl_tls_tr;
    if (!tr) return;
    if (tr->gc_lock_depth > 0 || gc_stw_owner == tr) return;
    if (__atomic_load_n(&tr->gc_state, __ATOMIC_RELAXED) == HPHL_GC_IDLE) return;
    tr->safe_sp = NULL;
    __atomic_store_n(&tr->gc_state, HPHL_GC_IDLE, __ATOMIC_SEQ_CST);
    if (__builtin_expect(__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE) != 0, 0)) {
        gc_stw_lock();
        gc_stw_wake_parked();
        gc_stw_unlock();
    }
}

void hphl_gc_leave_idle(void) {
    hphl_gc_leave_native();
}

/* =========================================================================
 * 3. Estado Global do Heap, Page-Set Dinâmico e Class Descriptor Table
 * ========================================================================= */
static HphlArenaBlock* gc_tlab_blocks = NULL;

static size_t gc_cap_young = GC_INIT_CAP;
static size_t gc_count_young = 0;
static void** gc_registered_young = NULL;
static unsigned char* gc_young_age = NULL;
static size_t gc_young_age_cap = GC_INIT_CAP;

static size_t gc_cap_old = GC_INIT_CAP;
static size_t gc_count_old = 0;
static void** gc_registered_old = NULL;

static int gc_promo_age_cached = -1;
static inline int gc_promo_age(void) {
    if (gc_promo_age_cached < 0) {
        const char* v = getenv("HPHL_GC_PROMO_AGE");
        if (v && *v) {
            long n = atol(v);
            if (n > 0 && n < 1000000) { gc_promo_age_cached = (int)n; return gc_promo_age_cached; }
        }
        gc_promo_age_cached = GC_PROMO_AGE;
    }
    return gc_promo_age_cached;
}

typedef struct {
    int size;
    int nbytes;
    const unsigned char* bitmap;
} ClassDescEntry;

static ClassDescEntry* class_desc_table = NULL;
static int class_desc_cap = 0;
static int class_desc_count = 0;

static inline int hphl_hdr_class_id(unsigned long long* hdr);

int hphl_set_class_desc(int size, int nbytes, const unsigned char* bm) {
    hphl_gc_lock();
    int id = class_desc_count + 1;
    if (id > HPHL_HDR_CLSID_MAX) { hphl_gc_unlock(); return -1; }
    if (id >= class_desc_cap) {
        int ncap = class_desc_cap ? class_desc_cap * 2 : 256;
        while (ncap <= id) ncap *= 2;
        ClassDescEntry* nb = (ClassDescEntry*)realloc(class_desc_table, (size_t)ncap * sizeof(ClassDescEntry));
        if (!nb) { hphl_gc_unlock(); return -1; }
        memset(nb + class_desc_cap, 0, (size_t)(ncap - class_desc_cap) * sizeof(ClassDescEntry));
        class_desc_table = nb;
        class_desc_cap = ncap;
    }
    class_desc_count = id;
    ClassDescEntry* e = &class_desc_table[id];
    e->size = size;
    e->nbytes = (nbytes > 0) ? nbytes : 0;
    e->bitmap = (nbytes > 0) ? bm : NULL;
    hphl_gc_unlock();
    return id;
}

static inline ClassDescEntry* get_class_desc(int id) {
    if (id <= 0 || id > class_desc_count || !class_desc_table) return NULL;
    return &class_desc_table[id];
}

static uintptr_t gc_heap_min = (uintptr_t)-1;
static uintptr_t gc_heap_max = 0;

/* GC-003 + Zero-VirtualQuery VM Page-Set (lock-free reader safe + O(1) remove) */
#define GC_PAGE_SET_INIT_CAP 32768
#define GC_PAGE_TOMBSTONE    ((uintptr_t)2)

typedef struct GcPageTable {
    uintptr_t* slots;
    size_t cap;
    int shift;
    struct GcPageTable* retired_next;
} GcPageTable;

static GcPageTable* gc_pt = NULL;
static GcPageTable* gc_pt_retired = NULL;
static size_t gc_page_len = 0;
static size_t gc_page_tombstones = 0;

static inline size_t gc_align_page_up(size_t n) {
    return (n + 4095ULL) & ~(size_t)4095ULL;
}

static inline size_t gc_large_map_size(size_t payload_sz) {
    size_t aligned = (payload_sz + 8 + 15) & ~(size_t)15;
    return gc_align_page_up(aligned);
}

static void* gc_vm_alloc(size_t bytes, size_t* out_map_sz) {
    size_t msz = gc_align_page_up(bytes);
    if (out_map_sz) *out_map_sz = msz;
#ifdef _WIN32
    return VirtualAlloc(NULL, msz, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void* p = mmap(NULL, msz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? NULL : p;
#endif
}

static void gc_vm_free(void* p, size_t map_sz) {
    if (!p) return;
#ifdef _WIN32
    (void)map_sz;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, map_sz);
#endif
}

static void gc_pt_retire_drain_stw(void) {
    GcPageTable* cur = gc_pt_retired;
    gc_pt_retired = NULL;
    while (cur) {
        GcPageTable* nxt = cur->retired_next;
        if (cur->slots) free(cur->slots);
        free(cur);
        cur = nxt;
    }
}

static void gc_page_set_grow(void) {
    GcPageTable* old = gc_pt;
    size_t target = (gc_page_len + 1) * 2;
    size_t ncap = old ? old->cap : GC_PAGE_SET_INIT_CAP;
    if (old && (gc_page_len + 1) * 10 >= old->cap * 5) ncap = old->cap * 2;
    while (ncap < target) ncap *= 2;
    GcPageTable* npt = (GcPageTable*)malloc(sizeof(GcPageTable));
    uintptr_t* nt = (uintptr_t*)calloc(ncap, sizeof(uintptr_t));
    if (!npt || !nt) { free(npt); free(nt); hphl_panic("gc_page_set: sem memoria"); return; }
    int bits = 0;
    for (size_t t = ncap; t > 1; t >>= 1) bits++;
    int nshift = 64 - bits;
    size_t nmask = ncap - 1;
    size_t kept = 0;
    if (old && old->slots) {
        for (size_t i = 0; i < old->cap; i++) {
            uintptr_t pg = old->slots[i];
            if (pg == 0 || pg == GC_PAGE_TOMBSTONE) continue;
            size_t idx = (size_t)(((uint64_t)(pg >> 12) * 0x9e3779b97f4a7c15ULL) >> nshift) & nmask;
            while (nt[idx] != 0) idx = (idx + 1) & nmask;
            nt[idx] = pg;
            kept++;
        }
    }
    npt->slots = nt;
    npt->cap = ncap;
    npt->shift = nshift;
    npt->retired_next = NULL;
    __atomic_store_n(&gc_pt, npt, __ATOMIC_RELEASE);
    gc_page_len = kept;
    gc_page_tombstones = 0;
    if (old) {
        old->retired_next = gc_pt_retired;
        gc_pt_retired = old;
    }
}

static inline void gc_page_set_insert_ex(uintptr_t page, int is_perm) {
    page &= ~(uintptr_t)0xFFF;
    if (page == 0) return;
    if (!gc_pt || (gc_page_len + gc_page_tombstones + 1) * 10 >= gc_pt->cap * 6) {
        gc_page_set_grow();
    }
    GcPageTable* pt = gc_pt;
    uintptr_t val = page | (is_perm ? (uintptr_t)1 : (uintptr_t)0);
    size_t mask = pt->cap - 1;
    size_t idx = (size_t)(((uint64_t)(page >> 12) * 0x9e3779b97f4a7c15ULL) >> pt->shift) & mask;
    size_t first_tomb = (size_t)-1;
    for (;;) {
        uintptr_t cur = pt->slots[idx];
        if (cur == 0) {
            size_t dst = (first_tomb != (size_t)-1) ? first_tomb : idx;
            if (first_tomb != (size_t)-1 && gc_page_tombstones > 0) gc_page_tombstones--;
            __atomic_store_n(&pt->slots[dst], val, __ATOMIC_RELEASE);
            gc_page_len++;
            return;
        }
        if (cur == GC_PAGE_TOMBSTONE) {
            if (first_tomb == (size_t)-1) first_tomb = idx;
        } else if ((cur & ~(uintptr_t)1) == page) {
            if (is_perm && !(cur & 1)) __atomic_store_n(&pt->slots[idx], val, __ATOMIC_RELEASE);
            return;
        }
        idx = (idx + 1) & mask;
    }
}

static inline void gc_page_set_remove(uintptr_t page) {
    page &= ~(uintptr_t)0xFFF;
    if (page == 0 || !gc_pt) return;
    GcPageTable* pt = gc_pt;
    size_t mask = pt->cap - 1;
    size_t idx = (size_t)(((uint64_t)(page >> 12) * 0x9e3779b97f4a7c15ULL) >> pt->shift) & mask;
    for (;;) {
        uintptr_t cur = pt->slots[idx];
        if (cur == 0) return;
        if (cur != GC_PAGE_TOMBSTONE && (cur & ~(uintptr_t)1) == page) {
            __atomic_store_n(&pt->slots[idx], GC_PAGE_TOMBSTONE, __ATOMIC_RELEASE);
            if (gc_page_len > 0) gc_page_len--;
            gc_page_tombstones++;
            return;
        }
        idx = (idx + 1) & mask;
    }
}

static inline void gc_page_set_insert(uintptr_t page) {
    gc_page_set_insert_ex(page, 0);
}

/* Retorna: 0 = ausente, 1 = presente (pode sofrer OS free), 2 = página GC VM/TLAB garantida */
static inline int gc_page_set_lookup(uintptr_t page) {
    page &= ~(uintptr_t)0xFFF;
    GcPageTable* pt = __atomic_load_n(&gc_pt, __ATOMIC_ACQUIRE);
    if (page == 0 || !pt || pt->cap == 0) return 0;
    size_t mask = pt->cap - 1;
    size_t idx = (size_t)(((uint64_t)(page >> 12) * 0x9e3779b97f4a7c15ULL) >> pt->shift) & mask;
    for (;;) {
        uintptr_t cur = __atomic_load_n(&pt->slots[idx], __ATOMIC_RELAXED);
        if (cur == 0) return 0;
        if (cur != GC_PAGE_TOMBSTONE && (cur & ~(uintptr_t)1) == page) return (cur & 1) ? 2 : 1;
        idx = (idx + 1) & mask;
    }
}

static inline int gc_page_set_contains(uintptr_t page) {
    return gc_page_set_lookup(page) != 0;
}

#ifdef _WIN32
#define GC_VALID_PAGE_CACHE_BITS 16
#define GC_VALID_PAGE_CACHE_SIZE (1 << GC_VALID_PAGE_CACHE_BITS)
#define GC_VALID_PAGE_CACHE_MASK (GC_VALID_PAGE_CACHE_SIZE - 1)
/* Empacota (epoch:28 bits | page>>12:36 bits) em 1 única uint64_t atômica:
 * zero torn-reads entre threads, invalidação O(1) em 2 ns a cada STW/OS-free,
 * e 1 ciclo no write-barrier fora de STW! */
static volatile int gc_any_os_freed = 0;
static uint64_t gc_valid_page_cache[GC_VALID_PAGE_CACHE_SIZE];
static volatile uint32_t gc_page_cache_epoch = 1;
static size_t gc_vq_calls = 0;

static inline size_t gc_page_cache_slot(uintptr_t page) {
    return (size_t)(((uint64_t)(page >> 12) * 0x9e3779b97f4a7c15ULL) >> (64 - GC_VALID_PAGE_CACHE_BITS)) & GC_VALID_PAGE_CACHE_MASK;
}

static inline uint64_t gc_page_cache_pack(uintptr_t page, uint32_t ep) {
    return (((uint64_t)(ep & 0x0FFFFFFFu)) << 36) | (((uint64_t)(page >> 12)) & 0x0000000FFFFFFFFFULL);
}

/* Invalidação O(1) por epoch: garante que nenhuma página marcada PAGE_NOACCESS /
 * descomitida por free(), mem_free(), driver Vulkan ou gc_bg_thread permaneça
 * em cache entre ciclos STW! */
static inline void gc_invalidate_page_cache(void) {
    uint32_t next = __atomic_add_fetch(&gc_page_cache_epoch, 1, __ATOMIC_ACQ_REL) & 0x0FFFFFFFu;
    if (__builtin_expect(next == 0, 0)) {
        memset(gc_valid_page_cache, 0, sizeof(gc_valid_page_cache));
        __atomic_store_n(&gc_page_cache_epoch, 1, __ATOMIC_RELEASE);
    }
}

static inline void gc_notify_os_free_range(uintptr_t start, uintptr_t end) {
    (void)start; (void)end;
    __atomic_store_n(&gc_any_os_freed, 1, __ATOMIC_RELEASE);
    gc_invalidate_page_cache();
}

static inline int is_page_committed(void* p, int want_write) {
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    if (page == 0) return 0;
    uint32_t ep = __atomic_load_n(&gc_page_cache_epoch, __ATOMIC_ACQUIRE) & 0x0FFFFFFFu;
    size_t slot = gc_page_cache_slot(page);
    uint64_t key = gc_page_cache_pack(page, ep);
    if (__builtin_expect(ep != 0 &&
                         __atomic_load_n(&gc_valid_page_cache[slot], __ATOMIC_RELAXED) == key, 1)) {
        return 1;
    }

    __atomic_fetch_add(&gc_vq_calls, 1, __ATOMIC_RELAXED);
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    DWORD prot = mbi.Protect;
    if (prot & (PAGE_NOACCESS | PAGE_GUARD)) return 0;

    DWORD base_prot = prot & 0xFF;
    int is_writable = (base_prot == PAGE_READWRITE ||
                       base_prot == PAGE_WRITECOPY ||
                       base_prot == PAGE_EXECUTE_READWRITE ||
                       base_prot == PAGE_EXECUTE_WRITECOPY);
    if (want_write) {
        if (!is_writable) return 0;
    } else {
        int is_readable = is_writable ||
                          base_prot == PAGE_READONLY ||
                          base_prot == PAGE_EXECUTE_READ;
        if (!is_readable) return 0;
    }

    /* Cacheia páginas graváveis com o epoch atual (invalidado em O(1) a cada STW e OS-free). */
    if (is_writable && ep != 0) {
        uintptr_t reg_start = (uintptr_t)mbi.BaseAddress;
        uintptr_t reg_end = reg_start + mbi.RegionSize;
        uintptr_t fill_end = page + 0x10000ULL; /* máx 64 KiB a partir da página consultada */
        if (fill_end > reg_end) fill_end = reg_end;
        for (uintptr_t pg = page; pg < fill_end; pg += 0x1000) {
            size_t s = gc_page_cache_slot(pg);
            __atomic_store_n(&gc_valid_page_cache[s], gc_page_cache_pack(pg, ep), __ATOMIC_RELAXED);
        }
    }
    return 1;
}

static inline int is_address_writable(void* p) {
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    int st = gc_page_set_lookup(page);
    if (st == 0) return 0;
    if (st == 2) return 1; /* página interior de TLAB: nunca devolvida ao OS */
    return is_page_committed(p, 1);
}
static inline int is_address_readable(void* p) {
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    int st = gc_page_set_lookup(page);
    if (st == 0) return 0;
    if (st == 2) return 1; /* página interior de TLAB: nunca devolvida ao OS */
    return is_page_committed(p, 0);
}
#else
static size_t gc_vq_calls = 0;
static inline void gc_invalidate_page_cache(void) {}
static inline void gc_notify_os_free_range(uintptr_t start, uintptr_t end) { (void)start; (void)end; }
static inline int is_address_readable(void* p) {
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    return gc_page_set_contains(page);
}
static inline int is_address_writable(void* p) {
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    return gc_page_set_contains(page);
}
#endif

static inline void gc_track_heap_range_ex(uintptr_t start, uintptr_t end, int mode) {
    if (start < gc_heap_min) gc_heap_min = start;
    if (end > gc_heap_max) gc_heap_max = end;
    if (end > start) {
        uintptr_t p0 = start & ~(uintptr_t)0xFFF;
        uintptr_t p1 = (end - 1) & ~(uintptr_t)0xFFF;
        for (uintptr_t pg = p0; pg <= p1; pg += 0x1000) {
            /* mode == 2: região VM exclusiva do GC (VirtualAlloc/mmap) -> TODAS as páginas
             * são isoladas de malloc vizinho e untracked antes de VirtualFree -> 0 VirtualQuery! */
            int perm = (mode == 2) ? 1 : ((mode == 1 && pg > p0 && pg < p1) ? 1 : 0);
            gc_page_set_insert_ex(pg, perm);
        }
    }
}

static inline void gc_untrack_vm_range(uintptr_t start, uintptr_t end) {
    if (end <= start) return;
    uintptr_t p0 = start & ~(uintptr_t)0xFFF;
    uintptr_t p1 = (end - 1) & ~(uintptr_t)0xFFF;
    for (uintptr_t pg = p0; pg <= p1; pg += 0x1000) {
        gc_page_set_remove(pg);
    }
}

static inline void gc_track_heap_range(uintptr_t start, uintptr_t end) {
    gc_track_heap_range_ex(start, end, 0);
}

/* =========================================================================
 * 4. Helpers de Header, Validação de Ponteiros e Env Flags
 * ========================================================================= */
static int gc_safe_env_cached = -1;
static inline int hphl_safe_env(void) {
    if (gc_safe_env_cached < 0)
        gc_safe_env_cached = getenv("HPHL_SAFE") ? 1 : 0;
    return gc_safe_env_cached;
}

static int gc_env_nofree = -1;
static inline int gc_nofree_env(void) {
    if (gc_env_nofree < 0) gc_env_nofree = getenv("HPHL_GC_NOFREE") ? 1 : 0;
    return gc_env_nofree;
}

static int gc_env_bg = -1;
static inline int gc_bg_enabled(void) {
    if (gc_env_bg < 0) {
        const char* v = getenv("HPHL_GC_BG");
        gc_env_bg = (v && v[0] == '0') ? 0 : 1;
    }
    return gc_env_bg;
}

static int gc_env_trace = -1;
static inline int gc_trace_env(void) {
    if (gc_env_trace < 0) gc_env_trace = getenv("HPHL_GC_TRACE") ? 1 : 0;
    return gc_env_trace;
}

static int gc_env_profile = -1;
static inline int gc_profile_env(void) {
    if (gc_env_profile < 0) gc_env_profile = getenv("HPHL_GC_PROFILE") ? 1 : 0;
    return gc_env_profile;
}

static inline unsigned long long hphl_hdr_size(unsigned long long* hdr) { return hdr[0] & HPHL_HDR_SIZE_MASK; }
static inline int                hphl_hdr_gen(unsigned long long* hdr)  { return (int)((hdr[0] & HPHL_HDR_GEN_BIT) != 0); }
static inline int                hphl_hdr_mark(unsigned long long* hdr) { return (int)((hdr[0] & HPHL_HDR_MARK_BIT) != 0); }
static inline void               hphl_hdr_set_mark(unsigned long long* hdr, int v) {
    if (v) hdr[0] |= HPHL_HDR_MARK_BIT; else hdr[0] &= ~HPHL_HDR_MARK_BIT;
}
static inline void               hphl_hdr_set_gen(unsigned long long* hdr, int old) {
    if (old) hdr[0] |= HPHL_HDR_GEN_BIT; else hdr[0] &= ~HPHL_HDR_GEN_BIT;
}
static inline int                hphl_hdr_class_id(unsigned long long* hdr) {
    return (int)((hdr[0] & HPHL_HDR_CLSID_MASK) >> HPHL_HDR_CLSID_SHIFT);
}
static inline void               hphl_hdr_set_class_id(unsigned long long* hdr, int cid) {
    hdr[0] = (hdr[0] & ~HPHL_HDR_CLSID_MASK) | (((unsigned long long)cid << HPHL_HDR_CLSID_SHIFT) & HPHL_HDR_CLSID_MASK);
}

static inline int isPlausibleGC(void* p) {
    uintptr_t v = (uintptr_t)p;
    if (v < 0x10000 || v > 0x00007FFFFFFFFFFFULL) return 0;
    if ((v & 7) != 0) return 0;
    if (gc_heap_min <= gc_heap_max) {
        if (v < gc_heap_min || v > gc_heap_max) return 0;
    } else {
        return 0;
    }
    return 1;
}

static inline int hasGCHdr(void* p) {
    if (!isPlausibleGC(p)) return 0;
    if (!is_address_writable((char*)p - 8)) return 0;
    unsigned long long w = *HPHL_HDR_PTR(p);
    if ((w & HPHL_HDR_MAGIC_MASK) != HPHL_HDR_MAGIC_BIT) return 0;
    if (w & HPHL_HDR_DEAD_BIT) return 0;
    unsigned long long sz = w & HPHL_HDR_SIZE_MASK;
    if (sz == 0 || sz > 0x40000000ULL) return 0;
    return 1;
}

static int gc_is_registered(void* p) {
    return hasGCHdr(p);
}

static inline int gc_obj_alive_after_mark(unsigned long long* hdr, int has_roots) {
    if (hdr[0] & HPHL_HDR_DEAD_BIT) return 0;
    if (has_roots) return hphl_hdr_mark(hdr);
    return 1;
}

/* =========================================================================
 * 5. GC-006: Background Helper Thread (TLAB Pre-Zeroing + Concurrent Free)
 *    + Pool Compartilhado de TLAB Reciclados
 * ========================================================================= */
#define GC_PREZERO_TARGET_BLOCKS 4
static HphlArenaBlock* gc_prezero_head = NULL;
static int gc_prezero_count = 0;

typedef struct GcBgFreeNode {
    struct GcBgFreeNode* next;
    size_t vm_size; /* 0 = CRT free(), > 0 = gc_vm_free(node, vm_size) */
} GcBgFreeNode;
static GcBgFreeNode* gc_bg_free_head = NULL;

static unsigned long long* gc_shared_tlab_free[HPHL_TC_BIN_MAX];

static volatile int gc_bg_started = 0;
static volatile int gc_bg_stop = 0;
static volatile int gc_bg_pause_req = 0;
static volatile int gc_bg_in_free = 0;
static int gc_bg_quiesce_depth = 0;
#ifdef _WIN32
static HANDLE gc_bg_thread = NULL;
#else
static pthread_t gc_bg_thread;
#endif

/* Deve ser chamado sob hphl_gc_lock(): impede gc_bg_thread de chamar free()
 * concorrentemente durante varreduras STW ou marcação incremental. */
static inline void gc_bg_quiesce_enter(void) {
    if (++gc_bg_quiesce_depth == 1) {
        __atomic_store_n(&gc_bg_pause_req, 1, __ATOMIC_SEQ_CST);
        while (__atomic_load_n(&gc_bg_in_free, __ATOMIC_ACQUIRE)) {
            gc_cpu_pause();
        }
#ifdef _WIN32
        if (__atomic_exchange_n(&gc_any_os_freed, 0, __ATOMIC_ACQ_REL) != 0) {
            gc_invalidate_page_cache();
        }
#endif
    }
}

static inline void gc_bg_quiesce_leave(void) {
    if (gc_bg_quiesce_depth <= 0) return;
    if (--gc_bg_quiesce_depth == 0) {
        __atomic_store_n(&gc_bg_pause_req, 0, __ATOMIC_RELEASE);
    }
}

static void gc_bg_queue_os_free_vm(void* raw_hdr, size_t vm_size) {
    if (!raw_hdr) return;
    if (hphl_safe_env() || !gc_bg_enabled() || __atomic_load_n(&gc_is_shutting_down, __ATOMIC_ACQUIRE)) {
        if (vm_size > 0) gc_vm_free(raw_hdr, vm_size);
        else { free(raw_hdr); gc_invalidate_page_cache(); }
        return;
    }
    GcBgFreeNode* node = (GcBgFreeNode*)raw_hdr;
    node->vm_size = vm_size;
    gc_bg_lock();
    node->next = gc_bg_free_head;
    gc_bg_free_head = node;
    gc_bg_wake();
    gc_bg_unlock();
}

static void gc_bg_queue_os_free(void* raw_hdr) {
    gc_bg_queue_os_free_vm(raw_hdr, 0);
}

static void gc_bg_do_work_once(void) {
    /* 0. Durante STW/marcação incremental, cede o núcleo sem chamar free() */
    if (__atomic_load_n(&gc_bg_pause_req, __ATOMIC_ACQUIRE)) {
#ifdef _WIN32
        Sleep(1);
#else
        sched_yield();
#endif
        return;
    }

    /* 1. Drena fila de free() de blocos mortos fora do STW (pausa imediatamente se STW pedir) */
    GcBgFreeNode* to_free = NULL;
    gc_bg_lock();
    if (!__atomic_load_n(&gc_bg_pause_req, __ATOMIC_ACQUIRE)) {
        to_free = gc_bg_free_head;
        gc_bg_free_head = NULL;
    }
    int need_prezero = (gc_prezero_count < GC_PREZERO_TARGET_BLOCKS) && !gc_bg_stop;
    gc_bg_unlock();

    while (to_free) {
        if (__atomic_load_n(&gc_bg_pause_req, __ATOMIC_ACQUIRE)) {
            GcBgFreeNode* tail = to_free;
            while (tail->next) tail = tail->next;
            gc_bg_lock();
            tail->next = gc_bg_free_head;
            gc_bg_free_head = to_free;
            gc_bg_unlock();
            break;
        }
        __atomic_store_n(&gc_bg_in_free, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&gc_bg_pause_req, __ATOMIC_SEQ_CST)) {
            __atomic_store_n(&gc_bg_in_free, 0, __ATOMIC_RELEASE);
            continue;
        }
        GcBgFreeNode* next = to_free->next;
        size_t vmsz = to_free->vm_size;
        if (vmsz > 0) {
            gc_vm_free(to_free, vmsz);
            __atomic_store_n(&gc_bg_in_free, 0, __ATOMIC_RELEASE);
        } else {
            free(to_free);
            __atomic_store_n(&gc_bg_in_free, 0, __ATOMIC_RELEASE);
            gc_invalidate_page_cache();
        }
        to_free = next;
    }

    /* 2. Pré-aloca e pré-falta páginas de blocos TLAB de 1 MiB via VM (OS já zera!) */
    while (need_prezero && !__atomic_load_n(&gc_bg_stop, __ATOMIC_ACQUIRE)) {
        size_t req_sz = sizeof(HphlArenaBlock) + HPHL_TLAB_SIZE;
        size_t map_sz = 0;
        HphlArenaBlock* blk = (HphlArenaBlock*)gc_vm_alloc(req_sz, &map_sz);
        if (!blk) break;
        /* Pré-falta 1 byte por página 4 KiB fora de qualquer lock (evita page-fault em workers!) */
        for (size_t off = 0; off < map_sz; off += 4096) {
            ((volatile char*)blk)[off] = 0;
        }
        blk->used = 0;
        blk->cap = map_sz - sizeof(HphlArenaBlock);
        blk->pad = map_sz;
        gc_bg_lock();
        if (gc_bg_stop || gc_prezero_count >= GC_PREZERO_TARGET_BLOCKS) {
            gc_bg_unlock();
            gc_vm_free(blk, map_sz);
            break;
        }
        blk->next = gc_prezero_head;
        gc_prezero_head = blk;
        gc_prezero_count++;
        need_prezero = (gc_prezero_count < GC_PREZERO_TARGET_BLOCKS);
        gc_bg_unlock();
    }
}

#ifdef _WIN32
static DWORD WINAPI gc_bg_thread_entry(LPVOID param) {
    (void)param;
    for (;;) {
        gc_bg_do_work_once();
        gc_bg_lock();
        while (!gc_bg_stop && !gc_bg_free_head && gc_prezero_count >= GC_PREZERO_TARGET_BLOCKS) {
            gc_bg_wait();
        }
        int stop = gc_bg_stop;
        gc_bg_unlock();
        if (stop) break;
    }
    gc_bg_do_work_once();
    return 0;
}
#else
static void* gc_bg_thread_entry(void* param) {
    (void)param;
    for (;;) {
        gc_bg_do_work_once();
        gc_bg_lock();
        while (!gc_bg_stop && !gc_bg_free_head && gc_prezero_count >= GC_PREZERO_TARGET_BLOCKS) {
            gc_bg_wait();
        }
        int stop = gc_bg_stop;
        gc_bg_unlock();
        if (stop) break;
    }
    gc_bg_do_work_once();
    return NULL;
}
#endif

static void gc_ensure_atexit(void);

static void gc_bg_ensure_started(void) {
    if (!gc_bg_enabled() || __atomic_load_n(&gc_is_shutting_down, __ATOMIC_ACQUIRE)) return;
    if (__builtin_expect(__atomic_load_n(&gc_bg_started, __ATOMIC_ACQUIRE), 1)) return;
    gc_ensure_atexit();
    gc_bg_lock();
    if (!gc_bg_started && !gc_bg_stop) {
#ifdef _WIN32
        gc_bg_thread = CreateThread(NULL, 0, gc_bg_thread_entry, NULL, 0, NULL);
        if (gc_bg_thread) __atomic_store_n(&gc_bg_started, 1, __ATOMIC_RELEASE);
#else
        if (pthread_create(&gc_bg_thread, NULL, gc_bg_thread_entry, NULL) == 0) {
            __atomic_store_n(&gc_bg_started, 1, __ATOMIC_RELEASE);
        }
#endif
    }
    gc_bg_unlock();
}

static void gc_bg_shutdown(void) {
    if (!__atomic_load_n(&gc_bg_started, __ATOMIC_ACQUIRE)) {
        /* Ainda pode haver nós enfileirados sem thread */
        gc_bg_lock();
        GcBgFreeNode* f = gc_bg_free_head; gc_bg_free_head = NULL;
        HphlArenaBlock* p = gc_prezero_head; gc_prezero_head = NULL; gc_prezero_count = 0;
        gc_bg_unlock();
        while (f) { GcBgFreeNode* n = f->next; if (f->vm_size > 0) gc_vm_free(f, f->vm_size); else free(f); f = n; }
        while (p) { HphlArenaBlock* n = p->next; gc_vm_free(p, p->pad); p = n; }
        return;
    }
    gc_bg_lock();
    gc_bg_stop = 1;
    gc_bg_wake();
    gc_bg_unlock();
#ifdef _WIN32
    if (gc_bg_thread) {
        WaitForSingleObject(gc_bg_thread, 2000);
        CloseHandle(gc_bg_thread);
        gc_bg_thread = NULL;
    }
#else
    pthread_join(gc_bg_thread, NULL);
#endif
    gc_bg_lock();
    GcBgFreeNode* f = gc_bg_free_head; gc_bg_free_head = NULL;
    HphlArenaBlock* p = gc_prezero_head; gc_prezero_head = NULL; gc_prezero_count = 0;
    memset(gc_shared_tlab_free, 0, sizeof(gc_shared_tlab_free));
    gc_bg_unlock();
    while (f) { GcBgFreeNode* n = f->next; if (f->vm_size > 0) gc_vm_free(f, f->vm_size); else free(f); f = n; }
    while (p) { HphlArenaBlock* n = p->next; gc_vm_free(p, p->pad); p = n; }
    __atomic_store_n(&gc_bg_started, 0, __ATOMIC_RELEASE);
    gc_bg_stop = 0;
}

/* ABI 200: lista livre intrusiva guarda o ponteiro next em hdr[1] (primeiro qword do payload morto). */
static void gc_shared_tlab_push_list(int b, unsigned long long* head, unsigned long long* tail) {
    if (!head || !tail || b < 0 || b >= HPHL_TC_BIN_MAX) return;
    gc_bg_lock();
    tail[1] = (unsigned long long)(uintptr_t)gc_shared_tlab_free[b];
    gc_shared_tlab_free[b] = head;
    gc_bg_unlock();
}

static unsigned long long* gc_shared_tlab_pop_batch(int b, int max_n) {
    if (b < 0 || b >= HPHL_TC_BIN_MAX) return NULL;
    if (!__atomic_load_n(&gc_shared_tlab_free[b], __ATOMIC_RELAXED)) return NULL;
    gc_bg_lock();
    unsigned long long* head = gc_shared_tlab_free[b];
    if (!head) { gc_bg_unlock(); return NULL; }
    unsigned long long* cur = head;
    int taken = 1;
    while (taken < max_n && cur[1] != 0) {
        cur = (unsigned long long*)(uintptr_t)cur[1];
        taken++;
    }
    gc_shared_tlab_free[b] = (unsigned long long*)(uintptr_t)cur[1];
    cur[1] = 0;
    gc_bg_unlock();
    return head;
}

/* =========================================================================
 * 6. Varredura de Objetos, Filas Grey (Minor & Incremental Major) e Stack Scan
 * ========================================================================= */
static size_t gc_stat_slots_scanned = 0;
static size_t gc_stat_objs_scanned = 0;
typedef int (*gc_visit_fn)(void* child, void* ud);

static int gc_scan_obj_range_ex(void* p, size_t slot_start, size_t slot_end,
                                gc_visit_fn visit, void* ud,
                                size_t* out_objs, size_t* out_slots) {
    if (!p) return 1;
    if (!is_address_readable(p)) return 1;
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    if (hdr[0] & (HPHL_HDR_NOSCAN_BIT | HPHL_HDR_DEAD_BIT)) return 1;
    size_t sz = (size_t)hphl_hdr_size(hdr);
    if (sz == 0) return 1;
    unsigned long long* fields = (unsigned long long*)p;
    size_t slots = sz / 8;
    if (slot_start >= slots) return 1;
    if (slot_end > slots) slot_end = slots;
    if (out_objs) (*out_objs)++;
    if (out_slots) (*out_slots) += (slot_end - slot_start);
    int cid = hphl_hdr_class_id(hdr);
    ClassDescEntry* cd = (cid > 0) ? get_class_desc(cid) : NULL;
    if (cd && cd->bitmap) {
        int nbytes = cd->nbytes;
        size_t bm_slots = (size_t)nbytes * 8;
        size_t bm_end = (slot_end < bm_slots) ? slot_end : bm_slots;
        size_t s = slot_start;
        while (s < bm_end) {
            int byte = (int)(s >> 3);
            unsigned int mask = cd->bitmap[byte];
            if (!mask) {
                s = ((s >> 3) + 1) << 3;
                continue;
            }
            unsigned int bit_off = (unsigned int)(s & 7);
            mask >>= bit_off;
            while (mask) {
                int tz = __builtin_ctz(mask);
                size_t idx = s + (size_t)tz;
                if (idx >= bm_end) break;
                void* cand = (void*)(uintptr_t)fields[idx];
                if (cand) {
                    if (hphl_safe_env() && isPlausibleGC(cand) && !hasGCHdr(cand)) {
                        fprintf(stderr, "hphl: HPHL_SAFE invalidptr obj=%p slot=%zu val=0x%llx\n",
                                p, idx, (unsigned long long)(uintptr_t)cand);
                        hphl_panic("HPHL_SAFE: slot de ponteiro com valor nao-gerenciado");
                    }
                    visit(cand, ud);
                }
                mask &= mask - 1;
            }
            s = ((s >> 3) + 1) << 3;
        }
        size_t tail_start = (slot_start > bm_slots) ? slot_start : bm_slots;
        for (size_t ts = tail_start; ts < slot_end; ts++) {
            if ((ts == tail_start || ((uintptr_t)&fields[ts] & 0xFFF) == 0) && !is_address_readable(&fields[ts])) break;
            void* cand = (void*)(uintptr_t)fields[ts];
            if (!cand || !hasGCHdr(cand)) continue;
            visit(cand, ud);
        }
        return 1;
    } else {
        for (size_t s = slot_start; s < slot_end; s++) {
            if ((s == slot_start || ((uintptr_t)&fields[s] & 0xFFF) == 0) && !is_address_readable(&fields[s])) break;
            void* cand = (void*)(uintptr_t)fields[s];
            if (!cand || !hasGCHdr(cand)) continue;
            visit(cand, ud);
        }
        return 0;
    }
}

static int gc_scan_obj_ex(void* p, gc_visit_fn visit, void* ud, size_t* out_objs, size_t* out_slots) {
    if (!p) return 1;
    if (!is_address_readable(p)) return 1;
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    if (hdr[0] & (HPHL_HDR_NOSCAN_BIT | HPHL_HDR_DEAD_BIT)) return 1;
    size_t sz = (size_t)hphl_hdr_size(hdr);
    if (sz == 0) return 1;
    unsigned long long* fields = (unsigned long long*)p;
    size_t slots = sz / 8;
    if (out_objs) (*out_objs)++;
    if (out_slots) (*out_slots) += slots;
    int cid = hphl_hdr_class_id(hdr);
    ClassDescEntry* cd = (cid > 0) ? get_class_desc(cid) : NULL;
    if (cd && cd->bitmap) {
        int nbytes = cd->nbytes;
        size_t bm_slots = (size_t)nbytes * 8;
        size_t bm_end = (slots < bm_slots) ? slots : bm_slots;
        for (int byte = 0; byte < nbytes; byte++) {
            unsigned int mask = cd->bitmap[byte];
            if (!mask) continue;
            size_t base = (size_t)byte << 3;
            while (mask) {
                int tz = __builtin_ctz(mask);
                size_t idx = base + (size_t)tz;
                if (idx >= bm_end) break;
                void* cand = (void*)(uintptr_t)fields[idx];
                if (cand) {
                    if (hphl_safe_env() && isPlausibleGC(cand) && !hasGCHdr(cand)) {
                        fprintf(stderr, "hphl: HPHL_SAFE invalidptr obj=%p slot=%zu val=0x%llx\n",
                                p, idx, (unsigned long long)(uintptr_t)cand);
                        hphl_panic("HPHL_SAFE: slot de ponteiro com valor nao-gerenciado");
                    }
                    visit(cand, ud);
                }
                mask &= mask - 1;
            }
        }
        for (size_t s = bm_slots; s < slots; s++) {
            if (((uintptr_t)&fields[s] & 0xFFF) == 0 && !is_address_readable(&fields[s])) break;
            void* cand = (void*)(uintptr_t)fields[s];
            if (!cand || !hasGCHdr(cand)) continue;
            visit(cand, ud);
        }
        return 1;
    } else {
        for (size_t s = 0; s < slots; s++) {
            if (((uintptr_t)&fields[s] & 0xFFF) == 0 && !is_address_readable(&fields[s])) break;
            void* cand = (void*)(uintptr_t)fields[s];
            if (!cand || !hasGCHdr(cand)) continue;
            visit(cand, ud);
        }
        return 0;
    }
}

static int gc_scan_obj(void* p, gc_visit_fn visit, void* ud) {
    return gc_scan_obj_ex(p, visit, ud, &gc_stat_objs_scanned, &gc_stat_slots_scanned);
}

#define GREY_INIT 64
static size_t grey_cap = GREY_INIT;
static size_t grey_count = 0;
static void** grey_list = NULL;

static void grey_init(void) {
    if (!grey_list) {
        grey_list = (void**)malloc(GREY_INIT * sizeof(void*));
        grey_cap = GREY_INIT;
    }
}

static void grey_push(void* p) {
    if (!p) return;
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    if (hphl_hdr_mark(hdr)) return;
    hphl_hdr_set_mark(hdr, 1);
    if (hdr[0] & HPHL_HDR_NOSCAN_BIT) return;
    grey_init();
    if (grey_count >= grey_cap) {
        size_t nc = grey_cap * 2;
        void** nb = (void**)realloc(grey_list, nc * sizeof(void*));
        if (!nb) { hphl_panic("grey_push: sem memoria"); return; }
        grey_list = nb;
        grey_cap = nc;
    }
    grey_list[grey_count++] = p;
}

static void* grey_pop(void) {
    if (grey_count == 0) return NULL;
    return grey_list[--grey_count];
}

static void grey_clear(void) { grey_count = 0; }

/* Visitor para Major GC (marca young + old) */
static int visit_grey(void* cand, void* ud) {
    (void)ud;
    if (!cand || !hasGCHdr(cand)) return 0;
    unsigned long long* hdr = HPHL_HDR_PTR(cand);
    if (hphl_hdr_mark(hdr)) return 0;
    grey_push(cand);
    return 0;
}

/* GC-001: Visitor para Minor GC — PARA imediatamente em objetos OLD (gen==1) */
static int visit_grey_minor(void* cand, void* ud) {
    if (!cand || !hasGCHdr(cand)) return 0;
    unsigned long long* hdr = HPHL_HDR_PTR(cand);
    if (hdr[0] & HPHL_HDR_GEN_BIT) return 0; /* OLD: nunca toca nem traça! */
    if (ud) *(int*)ud = 1; /* informa ao remembered-set scan que há ref young viva */
    if (hphl_hdr_mark(hdr)) return 0;
    grey_push(cand);
    return 0;
}

/* GC-005: Fila separada para Major GC incremental (contém SOMENTE objetos OLD!) */
typedef enum {
    GC_INC_IDLE     = 0,
    GC_INC_MARKING  = 1,
    GC_INC_REMARK   = 2,
    GC_INC_SWEEPING = 3,
    GC_INC_CLEARING = 4
} GcIncState;

static int gc_inc_state = GC_INC_IDLE;
static void** inc_grey_list = NULL;
static size_t inc_grey_cap = 0;
static size_t inc_grey_count = 0;
static void*  inc_scan_obj = NULL;
static size_t inc_scan_slot = 0;
static size_t inc_scan_total_slots = 0;
static size_t inc_clear_idx = 0;
static int    inc_sweep_freed_large = 0;
static int    gc_young_marks_dirty = 0;
static int    gc_old_marks_dirty = 0;
static void** inc_rescan_list = NULL;
static size_t inc_rescan_cap = 0;
static size_t inc_rescan_count = 0;
static void** inc_remark_young_list = NULL;
static size_t inc_remark_young_cap = 0;
static size_t inc_remark_young_count = 0;
static size_t inc_sweep_read_idx = 0;
static size_t inc_sweep_write_idx = 0;
static int inc_has_roots = 1;
static int inc_remark_retries = 0;
static long long inc_cycle_freed = 0;
static size_t gc_inc_old_count_at_last_finish = 0;
static size_t gc_inc_promoted_since_major = 0;

static void inc_grey_push(void* p) {
    if (!p) return;
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    if ((hdr[0] & HPHL_HDR_GEN_BIT) == 0) return; /* somente OLD */
    if (hdr[0] & HPHL_HDR_DEAD_BIT) return;
    if (hphl_hdr_mark(hdr)) return;
    hphl_hdr_set_mark(hdr, 1);
    if (hdr[0] & HPHL_HDR_NOSCAN_BIT) return;
    if (inc_grey_count >= inc_grey_cap) {
        size_t nc = inc_grey_cap ? inc_grey_cap * 2 : 256;
        void** nb = (void**)realloc(inc_grey_list, nc * sizeof(void*));
        if (!nb) { hphl_panic("inc_grey_push: sem memoria"); return; }
        inc_grey_list = nb;
        inc_grey_cap = nc;
    }
    inc_grey_list[inc_grey_count++] = p;
}

static void gc_inc_rescan_push(void* p) {
    if (!p) return;
    if (inc_rescan_count >= inc_rescan_cap) {
        size_t nc = inc_rescan_cap ? inc_rescan_cap * 2 : 128;
        void** nb = (void**)realloc(inc_rescan_list, nc * sizeof(void*));
        if (!nb) return;
        inc_rescan_list = nb;
        inc_rescan_cap = nc;
    }
    inc_rescan_list[inc_rescan_count++] = p;
}

static int visit_inc_old(void* cand, void* ud) {
    (void)ud;
    if (!cand || !hasGCHdr(cand)) return 0;
    unsigned long long* hdr = HPHL_HDR_PTR(cand);
    if ((hdr[0] & HPHL_HDR_GEN_BIT) == 0) return 0; /* young será varrido via visit_inc_remark */
    inc_grey_push(cand);
    return 0;
}

/* BUG-V2-043: Visitor O(live_young) para IDLE/REMARK incremental.
 * Objetos YOUNG nunca usam HPHL_HDR_CARD_BIT (write barrier ignora gen==0),
 * então usamos CARD_BIT temporariamente como visited-flag apenas em YOUNG vivos
 * alcançáveis a partir de roots/remembered, limpando apenas a lista ao final.
 * Nunca toca objetos YOUNG mortos (elimina scan O(1M) no STW Remark!). */
static int visit_inc_remark(void* cand, void* ud) {
    (void)ud;
    if (!cand || !hasGCHdr(cand)) return 0;
    unsigned long long* hdr = HPHL_HDR_PTR(cand);
    if (hdr[0] & HPHL_HDR_GEN_BIT) {
        inc_grey_push(cand);
        return 0;
    }
    if (hdr[0] & (HPHL_HDR_CARD_BIT | HPHL_HDR_NOSCAN_BIT | HPHL_HDR_DEAD_BIT)) return 0;
    hdr[0] |= HPHL_HDR_CARD_BIT;
    if (inc_remark_young_count >= inc_remark_young_cap) {
        size_t nc = inc_remark_young_cap ? inc_remark_young_cap * 2 : 256;
        void** nb = (void**)realloc(inc_remark_young_list, nc * sizeof(void*));
        if (!nb) {
            hdr[0] &= ~HPHL_HDR_CARD_BIT;
            hphl_panic("inc_remark_young: sem memoria");
            return 0;
        }
        inc_remark_young_list = nb;
        inc_remark_young_cap = nc;
    }
    inc_remark_young_list[inc_remark_young_count++] = cand;
    return 0;
}

static void gc_inc_drain_live_young_locked(void) {
    size_t idx = 0;
    while (idx < inc_remark_young_count) {
        void* p = inc_remark_young_list[idx++];
        gc_scan_obj(p, visit_inc_remark, NULL);
    }
    for (size_t i = 0; i < inc_remark_young_count; i++) {
        void* p = inc_remark_young_list[i];
        HPHL_HDR_WORD(p) &= ~HPHL_HDR_CARD_BIT;
    }
    inc_remark_young_count = 0;
}

int hphl_gc_step(int budget) {
    if (budget <= 0) budget = 64;
    gc_young_marks_dirty = 1;
    gc_old_marks_dirty = 1;
    int processed = 0;
    while (grey_count > 0 && processed < budget) {
        void* p = grey_pop();
        gc_scan_obj(p, visit_grey, NULL);
        processed++;
    }
    return (grey_count == 0) ? 1 : 0;
}

static void gc_push_stack_words(void** lo, void** hi, gc_visit_fn visit, void* ud) {
    if (!lo || !hi || lo >= hi) return;
    void** p = lo;
    while (p < hi) {
        void* cand = *p;
        if (cand && hasGCHdr(cand)) {
            visit(cand, ud);
        }
        p++;
    }
}

static int gc_conservative_stack_scan_enabled = -1;
static int gc_conservative_stack_check(void) {
    if (gc_conservative_stack_scan_enabled < 0) {
        const char* v = getenv("HPHL_GC_CONSERVATIVE");
        if (!v) gc_conservative_stack_scan_enabled = 1;
        else gc_conservative_stack_scan_enabled = (v[0] != '0') ? 1 : 0;
    }
    return gc_conservative_stack_scan_enabled;
}

void hphl_gc_push_stack(void* lo_addr, void* hi_addr) {
    void* base = hphl_get_stack_base();
    if (base && hi_addr > base) hi_addr = base;
    gc_push_stack_words((void**)lo_addr, (void**)hi_addr, visit_grey, NULL);
}

/* =========================================================================
 * 7. Thread Cache (non-TLAB) e Pool Class
 * ========================================================================= */
#define HPHL_TC_CAP_PER_BIN 32768
static void** tc_bins[HPHL_TC_BIN_MAX];
static size_t tc_len[HPHL_TC_BIN_MAX];

static inline void tc_ensure_bin(int b) {
    if (!tc_bins[b]) {
        tc_bins[b] = (void**)malloc(sizeof(void*) * HPHL_TC_CAP_PER_BIN);
    }
}

/* ABI 200: bloco total = 8B hdr + payload <= (16 << b).
 * Bin 0: 16B (payload <= 8), Bin 1: 32B (payload <= 24), Bin 2: 64B (payload <= 56)... */
static inline int tc_bin_for(size_t payload_sz) {
    size_t total = payload_sz + 8;
    if (total <= 16) return 0;
    if (total <= 32) return 1;
    if (total <= 64) return 2;
    if (total <= HPHL_TC_BIN_MAX_SZ) {
        return 60 - __builtin_clzll((unsigned long long)(total - 1));
    }
    return -1;
}

static void tc_refill_bin(int b) {
    tc_ensure_bin(b);
    if (!tc_bins[b]) return;
    size_t total_sz = (size_t)16 << b;
    size_t batch = 256;
    for (size_t i = 0; i < batch && tc_len[b] < HPHL_TC_CAP_PER_BIN; i++) {
        char* blk = (char*)malloc(total_sz);
        if (!blk) return;
        gc_track_heap_range((uintptr_t)blk, (uintptr_t)blk + total_sz);
        unsigned long long* hdr = (unsigned long long*)blk;
        hdr[0] = HPHL_HDR_MAGIC_BIT; /* sz=0 invalida hasGCHdr enquanto livre */
        tc_bins[b][tc_len[b]++] = (void*)(hdr + 1);
    }
}

void* hphl_tc_alloc(size_t n) {
    int b = tc_bin_for(n);
    if (b < 0) return NULL;
    hphl_gc_lock();
    if (tc_len[b] == 0) tc_refill_bin(b);
    void* p = (tc_len[b] > 0 && tc_bins[b]) ? tc_bins[b][--tc_len[b]] : NULL;
    hphl_gc_unlock();
    if (p && hphl_safe_env()) memset(p, 0xCD, n);
    return p;
}

void hphl_tc_free(void* payload, size_t n) {
    if (!payload) return;
    unsigned long long* hdr = HPHL_HDR_PTR(payload);
    int b = tc_bin_for(n);
    if (hdr[0] & HPHL_HDR_TLAB_BIT) {
        HphlThreadRoots* tr = hphl_get_thread_roots();
        if (__builtin_expect(b >= 0, 1)) {
            if (__builtin_expect(hphl_safe_env(), 0)) memset(payload, 0xDD, n);
            hdr[0] = HPHL_HDR_TLAB_BIT; /* magic=0, sz=0 invalida hasGCHdr */
            hdr[1] = (unsigned long long)(uintptr_t)tr->tlab.free_head[b];
            tr->tlab.free_head[b] = hdr;
            return;
        }
        hdr[0] = HPHL_HDR_TLAB_BIT;
        return;
    }
    if (b < 0) {
        size_t map_sz = gc_large_map_size(n);
        hdr[0] = 0;
        hphl_gc_lock();
        gc_untrack_vm_range((uintptr_t)hdr, (uintptr_t)hdr + map_sz);
        hphl_gc_unlock();
        gc_bg_queue_os_free_vm(hdr, map_sz);
        return;
    }
    hphl_gc_lock();
    tc_ensure_bin(b);
    if (hphl_safe_env() && tc_bins[b]) {
        for (size_t i = 0; i < tc_len[b]; i++) {
            if (tc_bins[b][i] == payload) {
                hphl_gc_unlock();
                fprintf(stderr, "hphl: HPHL_SAFE double-free em %p (bin %d)\n", payload, b);
                hphl_panic("HPHL_SAFE: double-free detectado");
            }
        }
        memset(payload, 0xDD, n);
    }
    if (tc_bins[b] && tc_len[b] < HPHL_TC_CAP_PER_BIN) {
        hdr[0] = HPHL_HDR_MAGIC_BIT; /* sz=0 invalida hasGCHdr enquanto livre */
        tc_bins[b][tc_len[b]++] = payload;
        hphl_gc_unlock();
    } else {
        hdr[0] = 0;
        gc_notify_os_free_range((uintptr_t)hdr, (uintptr_t)hdr + n + 8);
        hphl_gc_unlock();
        gc_bg_queue_os_free(hdr);
    }
}

static inline size_t gc_count_all(void) { return gc_count_young + gc_count_old; }

/* =========================================================================
 * 8. Stats, Timing e Root Set APIs
 * ========================================================================= */
static long long gc_collections = 0;
static long long gc_total_freed = 0;
static long long gc_max_pause_ns = 0;
static long long gc_last_freed = 0;
static long long gc_minor_count = 0;
static long long gc_major_count = 0;
static long long gc_inc_major_count = 0;
static long long gc_emerg_count = 0;
static long long gc_minor_time_ns = 0;
static long long gc_major_time_ns = 0;
static long long gc_inc_step_time_ns = 0;
static long long gc_stw_time_ns = 0;
static long long gc_total_alloc_objs = 0;
static long long gc_total_alloc_bytes = 0;

static inline long long hphl_gc_now_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    unsigned long long s = (unsigned long long)c.QuadPart / (unsigned long long)f.QuadPart;
    unsigned long long r = (unsigned long long)c.QuadPart % (unsigned long long)f.QuadPart;
    return (long long)(s * 1000000000ULL + (r * 1000000000ULL) / (unsigned long long)f.QuadPart);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}

long long hphl_gc_stats_collections(void) { return gc_collections; }
long long hphl_gc_stats_freed(void)       { return gc_total_freed; }
long long hphl_gc_stats_max_pause(void)   { return gc_max_pause_ns; }
long long hphl_gc_stats_last_freed(void)  { return gc_last_freed; }

static inline void gc_ensure_root_cap(HphlThreadRoots* tr, size_t need) {
    if (tr->count + need > tr->cap) {
        size_t nc = tr->cap ? tr->cap * 2 : GC_ROOT_INIT;
        while (nc < tr->count + need) nc *= 2;
        hphl_gc_lock();
        void** nb = (void**)realloc(tr->roots, nc * sizeof(void*));
        if (!nb) { hphl_gc_unlock(); hphl_panic("gc_roots: sem memoria"); return; }
        tr->roots = nb;
        tr->cap = nc;
        hphl_gc_unlock();
    }
}

static inline size_t gc_total_roots_count(void) {
    size_t total = 0;
    for (HphlThreadRoots* tr = hphl_all_thread_roots; tr; tr = tr->next) {
        if (tr->gc_state != HPHL_GC_EXITED) total += tr->count;
    }
    return total;
}

void hphl_gc_add_root(void* slot) {
    if (!slot) return;
    HphlThreadRoots* tr = hphl_get_thread_roots();
    gc_ensure_root_cap(tr, 1);
    tr->roots[tr->count++] = slot;
}

static void** gc_roots_perm = NULL;
static size_t gc_perm_cap = 0;
static size_t gc_perm_count = 0;

void hphl_gc_add_roots_batch(void* slots[], int n) {
    if (!slots || n <= 0) return;
    hphl_gc_lock();
    if (!gc_roots_perm) {
        gc_roots_perm = (void**)malloc(GC_ROOT_INIT * sizeof(void*));
        gc_perm_cap = GC_ROOT_INIT;
    }
    if (gc_perm_count + (size_t)n > gc_perm_cap) {
        size_t nc = gc_perm_cap ? gc_perm_cap : GC_ROOT_INIT;
        while (nc < gc_perm_count + (size_t)n) nc *= 2;
        void** nb = (void**)realloc(gc_roots_perm, nc * sizeof(void*));
        if (!nb) { hphl_gc_unlock(); hphl_panic("gc_add_roots_batch: sem memoria"); return; }
        gc_roots_perm = nb;
        gc_perm_cap = nc;
    }
    for (int i = 0; i < n; i++) {
        if (slots[i]) gc_roots_perm[gc_perm_count++] = slots[i];
    }
    hphl_gc_unlock();
}

void hphl_gc_remove_root(void* slot) {
    if (!slot) return;
    HphlThreadRoots* tr = hphl_get_thread_roots();
    for (size_t i = 0; i < tr->count; i++) {
        if (tr->roots[i] == slot) {
            tr->roots[i] = tr->roots[--tr->count];
            break;
        }
    }
}

void hphl_gc_remove_roots_batch(void* slots[], int n) {
    if (!slots || n <= 0) return;
    hphl_gc_lock();
    if (gc_roots_perm) {
        for (int i = 0; i < n; i++) {
            void* s = slots[i];
            if (!s) continue;
            for (size_t j = 0; j < gc_perm_count; j++) {
                if (gc_roots_perm[j] == s) {
                    gc_roots_perm[j] = gc_roots_perm[--gc_perm_count];
                    break;
                }
            }
        }
    }
    hphl_gc_unlock();
}

static inline void gc_seed_root_with(void* rv, gc_visit_fn visit, void* ud) {
    if (!rv) return;
    void* cand = rv;
    if (!hasGCHdr(cand)) {
        cand = *(void**)rv;
    }
    if (cand && hasGCHdr(cand)) {
        visit(cand, ud);
    }
}

void hphl_gc_register_slots(const int64_t* offs, void* base, int n) {
    if (!offs || !base || n <= 0) return;
    hphl_gc_safepoint_poll();
    HphlThreadRoots* tr = hphl_get_thread_roots();
    gc_ensure_root_cap(tr, (size_t)n);
    char* b = (char*)base;
    for (int i = 0; i < n; i++) {
        tr->roots[tr->count++] = (void**)(b + offs[i]);
    }
}

void hphl_gc_push_root1(void* s0) {
    hphl_gc_safepoint_poll();
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (__builtin_expect(tr->count + 1 > tr->cap, 0)) gc_ensure_root_cap(tr, 1);
    tr->roots[tr->count++] = (void**)s0;
}

void hphl_gc_push_root2(void* s0, void* s1) {
    hphl_gc_safepoint_poll();
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (__builtin_expect(tr->count + 2 > tr->cap, 0)) gc_ensure_root_cap(tr, 2);
    size_t c = tr->count;
    tr->roots[c]     = (void**)s0;
    tr->roots[c + 1] = (void**)s1;
    tr->count = c + 2;
}

void hphl_gc_push_root3(void* s0, void* s1, void* s2) {
    hphl_gc_safepoint_poll();
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (__builtin_expect(tr->count + 3 > tr->cap, 0)) gc_ensure_root_cap(tr, 3);
    size_t c = tr->count;
    tr->roots[c]     = (void**)s0;
    tr->roots[c + 1] = (void**)s1;
    tr->roots[c + 2] = (void**)s2;
    tr->count = c + 3;
}

void hphl_gc_pop_roots1(void) {
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (tr->count > 0) tr->count--;
}

void hphl_gc_pop_roots2(void) {
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (tr->count >= 2) tr->count -= 2;
    else tr->count = 0;
}

void hphl_gc_pop_roots3(void) {
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (tr->count >= 3) tr->count -= 3;
    else tr->count = 0;
}

void hphl_gc_register_addrs(void* slots[], int n) {
    if (!slots || n <= 0) return;
    hphl_gc_safepoint_poll();
    HphlThreadRoots* tr = hphl_get_thread_roots();
    gc_ensure_root_cap(tr, (size_t)n);
    if (n == 1) { tr->roots[tr->count++] = slots[0]; return; }
    if (n == 2) { tr->roots[tr->count] = slots[0]; tr->roots[tr->count + 1] = slots[1]; tr->count += 2; return; }
    if (n == 3) { tr->roots[tr->count] = slots[0]; tr->roots[tr->count + 1] = slots[1]; tr->roots[tr->count + 2] = slots[2]; tr->count += 3; return; }
    for (int i = 0; i < n; i++) tr->roots[tr->count++] = slots[i];
}

void hphl_gc_unregister_slots(const int64_t* offs, void* base, int n) {
    if (!offs || !base || n <= 0) return;
    HphlThreadRoots* tr = hphl_get_thread_roots();
    char* b = (char*)base;
    for (int i = 0; i < n; i++) {
        void** slot = (void**)(b + offs[i]);
        for (size_t j = 0; j < tr->count; j++) {
            if (tr->roots[j] == slot) {
                tr->roots[j] = tr->roots[--tr->count];
                break;
            }
        }
    }
}

void hphl_gc_pop_roots(int n) {
    if (n <= 0) return;
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if ((size_t)n <= tr->count) tr->count -= (size_t)n;
    else tr->count = 0;
}

void hphl_gc_frame_push(void** slots, int n) {
    hphl_gc_safepoint_poll();
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (tr->mark_count >= tr->mark_cap) {
        size_t nc = tr->mark_cap ? tr->mark_cap * 2 : GC_MARK_INIT;
        size_t* nb = (size_t*)realloc(tr->mark_stack, nc * sizeof(size_t));
        if (!nb) { hphl_panic("gc_frame_push: sem memoria"); return; }
        tr->mark_stack = nb;
        tr->mark_cap = nc;
    }
    tr->mark_stack[tr->mark_count++] = tr->count;
    if (slots && n > 0) {
        gc_ensure_root_cap(tr, (size_t)n);
        for (int i = 0; i < n; i++) tr->roots[tr->count++] = slots[i];
    }
}

void hphl_gc_frame_pop(void) {
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (tr->mark_count == 0) return;
    size_t mark = tr->mark_stack[--tr->mark_count];
    if (mark <= tr->count) tr->count = mark;
}

/* =========================================================================
 * 9. Card Table, Remembered Set e Write Barrier Thread-Safe (GC-003)
 * ========================================================================= */
#define GC_CARD_SIZE  512
#define GC_CARDS      (16 * 1024)
#define GC_CARDS_MASK (GC_CARDS - 1)
static unsigned char gc_cards[GC_CARDS];
static volatile int gc_cards_any_dirty = 0;

#define GC_REM_INIT 64
static size_t gc_rem_cap = GC_REM_INIT;
static size_t gc_rem_count = 0;
static void** gc_remembered = NULL;

void hphl_gc_cards_clear(void) {
    memset(gc_cards, 0, sizeof(gc_cards));
    __atomic_store_n(&gc_cards_any_dirty, 0, __ATOMIC_RELEASE);
}

static inline int gc_try_set_card_bit(unsigned long long* hdr) {
    unsigned long long old_val = __atomic_load_n(&hdr[0], __ATOMIC_RELAXED);
    for (;;) {
        if (old_val & HPHL_HDR_CARD_BIT) return 0;
        if (__atomic_compare_exchange_n(&hdr[0], &old_val, old_val | HPHL_HDR_CARD_BIT,
                                        1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return 1;
        }
    }
}

/* Chamado SOMENTE sob hphl_gc_lock() */
static void hphl_gc_rem_append_locked(void* p) {
    if (!gc_remembered) {
        gc_remembered = (void**)malloc(GC_REM_INIT * sizeof(void*));
        gc_rem_cap = GC_REM_INIT;
    }
    if (gc_rem_count >= gc_rem_cap) {
        size_t nc = gc_rem_cap ? gc_rem_cap * 2 : GC_REM_INIT;
        void** nb = (void**)realloc(gc_remembered, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_rem_add: sem memoria"); return; }
        gc_remembered = nb;
        gc_rem_cap = nc;
    }
    gc_remembered[gc_rem_count++] = p;
}

static void hphl_gc_rem_add(void* p) {
    if (!p) return;
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    if (!gc_try_set_card_bit(hdr)) return;
    hphl_gc_rem_append_locked(p);
}

static void gc_flush_thread_rem_locked(HphlThreadRoots* tr) {
    if (!tr || tr->rem_count == 0) return;
    if (!gc_remembered) {
        gc_remembered = (void**)malloc(GC_REM_INIT * sizeof(void*));
        gc_rem_cap = GC_REM_INIT;
    }
    if (gc_rem_count + tr->rem_count > gc_rem_cap) {
        size_t nc = gc_rem_cap ? gc_rem_cap * 2 : GC_REM_INIT;
        while (nc < gc_rem_count + tr->rem_count) nc *= 2;
        void** nb = (void**)realloc(gc_remembered, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_flush_rem: sem memoria"); return; }
        gc_remembered = nb;
        gc_rem_cap = nc;
    }
    memcpy(&gc_remembered[gc_rem_count], tr->rem_buf, tr->rem_count * sizeof(void*));
    gc_rem_count += tr->rem_count;
    tr->rem_count = 0;
}

static void gc_tls_rem_push(void* p) {
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (__builtin_expect(tr->rem_count < GC_TLS_REM_BUF_CAP, 1)) {
        tr->rem_buf[tr->rem_count++] = p;
        return;
    }
    hphl_gc_lock();
    gc_flush_thread_rem_locked(tr);
    hphl_gc_unlock();
    tr->rem_buf[tr->rem_count++] = p;
}

/* =========================================================================
 * 9b. Card Table por Objeto Grande (>= 4 KiB) em Granularidade de 512B
 *     Evita varrer 100k slots de list->items/arrays quando poucos elementos
 *     foram mutados (Minor GC, GC_INC_IDLE e GC_INC_REMARK em O(dirty_cards)).
 * ========================================================================= */
typedef struct GcLargeCardEntry {
    void* obj;
    size_t num_cards;
    size_t num_words;
    unsigned long long* minor_bits;
    unsigned long long* inc_bits;
    int minor_dirty;
    int inc_dirty;
} GcLargeCardEntry;

static GcLargeCardEntry* gc_lc_entries = NULL;
static size_t gc_lc_count = 0;
static size_t gc_lc_cap = 0;
static size_t* gc_lc_hash = NULL;  /* armazena (idx + 1), 0 = vazio */
static size_t gc_lc_hash_cap = 0;

static inline size_t gc_lc_hash_ptr(void* p) {
    uintptr_t x = (uintptr_t)p >> 4;
    x ^= x >> 17;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 31;
    return (size_t)x;
}

static void gc_lc_rehash_locked(size_t new_hcap) {
    if (new_hcap < 64) new_hcap = 64;
    size_t* nh = (size_t*)calloc(new_hcap, sizeof(size_t));
    if (!nh) { hphl_panic("gc_lc_rehash: sem memoria"); return; }
    size_t mask = new_hcap - 1;
    for (size_t i = 0; i < gc_lc_count; i++) {
        void* obj = gc_lc_entries[i].obj;
        if (!obj) continue;
        size_t h = gc_lc_hash_ptr(obj) & mask;
        while (nh[h] != 0) h = (h + 1) & mask;
        nh[h] = i + 1;
    }
    if (gc_lc_hash) free(gc_lc_hash);
    gc_lc_hash = nh;
    gc_lc_hash_cap = new_hcap;
}

static GcLargeCardEntry* gc_lc_find_or_create_locked(void* obj, size_t sz) {
    if (!obj || sz < GC_LARGE_CARD_OBJ_THRESH) return NULL;
    size_t want_cards = (sz + ((1u << GC_LARGE_CARD_SHIFT) - 1)) >> GC_LARGE_CARD_SHIFT;
    if (want_cards == 0) want_cards = 1;
    size_t want_words = (want_cards + 63) / 64;

    if (gc_lc_hash_cap == 0) gc_lc_rehash_locked(64);
    size_t mask = gc_lc_hash_cap - 1;
    size_t h = gc_lc_hash_ptr(obj) & mask;
    while (gc_lc_hash[h] != 0) {
        size_t idx = gc_lc_hash[h] - 1;
        if (gc_lc_entries[idx].obj == obj) {
            GcLargeCardEntry* e = &gc_lc_entries[idx];
            if (e->num_cards != want_cards) {
                free(e->minor_bits);
                free(e->inc_bits);
                e->num_cards = want_cards;
                e->num_words = want_words;
                e->minor_bits = (unsigned long long*)calloc(want_words, sizeof(unsigned long long));
                e->inc_bits = (unsigned long long*)calloc(want_words, sizeof(unsigned long long));
                e->minor_dirty = 0;
                e->inc_dirty = 0;
            }
            return e;
        }
        h = (h + 1) & mask;
    }

    if ((gc_lc_count + 1) * 10 >= gc_lc_hash_cap * 6) {
        gc_lc_rehash_locked(gc_lc_hash_cap * 2);
        mask = gc_lc_hash_cap - 1;
        h = gc_lc_hash_ptr(obj) & mask;
        while (gc_lc_hash[h] != 0) h = (h + 1) & mask;
    }
    if (gc_lc_count >= gc_lc_cap) {
        size_t nc = gc_lc_cap ? gc_lc_cap * 2 : 32;
        GcLargeCardEntry* ne = (GcLargeCardEntry*)realloc(gc_lc_entries, nc * sizeof(GcLargeCardEntry));
        if (!ne) { hphl_panic("gc_lc: sem memoria"); return NULL; }
        gc_lc_entries = ne;
        gc_lc_cap = nc;
    }
    size_t idx = gc_lc_count++;
    GcLargeCardEntry* e = &gc_lc_entries[idx];
    e->obj = obj;
    e->num_cards = want_cards;
    e->num_words = want_words;
    e->minor_bits = (unsigned long long*)calloc(want_words, sizeof(unsigned long long));
    e->inc_bits = (unsigned long long*)calloc(want_words, sizeof(unsigned long long));
    if (!e->minor_bits || !e->inc_bits) { hphl_panic("gc_lc_bits: sem memoria"); return NULL; }
    e->minor_dirty = 0;
    e->inc_dirty = 0;
    gc_lc_hash[h] = idx + 1;
    return e;
}

static void gc_lc_mark_card_locked(void* obj, size_t card_idx, int also_inc) {
    if (!obj || !hasGCHdr(obj)) return;
    unsigned long long* hdr = HPHL_HDR_PTR(obj);
    if ((hdr[0] & HPHL_HDR_GEN_BIT) == 0) return;
    if (hdr[0] & (HPHL_HDR_DEAD_BIT | HPHL_HDR_NOSCAN_BIT)) return;
    size_t sz = (size_t)hphl_hdr_size(hdr);
    if (sz < GC_LARGE_CARD_OBJ_THRESH) {
        hphl_gc_rem_add(obj);
        return;
    }
    GcLargeCardEntry* e = gc_lc_find_or_create_locked(obj, sz);
    if (!e) return;
    if (card_idx >= e->num_cards) card_idx = e->num_cards - 1;
    size_t w = card_idx >> 6;
    unsigned long long bit = 1ULL << (card_idx & 63);
    e->minor_bits[w] |= bit;
    e->minor_dirty = 1;
    if (also_inc) {
        e->inc_bits[w] |= bit;
        e->inc_dirty = 1;
    }
}

static void gc_lc_remove_dead_locked(void) {
    if (gc_lc_count == 0) return;
    size_t w = 0;
    int removed = 0;
    for (size_t i = 0; i < gc_lc_count; i++) {
        GcLargeCardEntry* e = &gc_lc_entries[i];
        int alive = 0;
        if (e->obj && hasGCHdr(e->obj)) {
            unsigned long long hw = HPHL_HDR_WORD(e->obj);
            if ((hw & HPHL_HDR_GEN_BIT) != 0 && (hw & HPHL_HDR_DEAD_BIT) == 0) {
                alive = 1;
            }
        }
        if (alive) {
            if (w != i) gc_lc_entries[w] = *e;
            w++;
        } else {
            if (e->minor_bits) free(e->minor_bits);
            if (e->inc_bits) free(e->inc_bits);
            removed = 1;
        }
    }
    gc_lc_count = w;
    if (removed) {
        size_t nh = 64;
        while (nh * 6 < (gc_lc_count + 1) * 10) nh *= 2;
        gc_lc_rehash_locked(nh);
    }
}

static void gc_lc_reset_all_locked(void) {
    gc_lc_remove_dead_locked();
    for (size_t i = 0; i < gc_lc_count; i++) {
        GcLargeCardEntry* e = &gc_lc_entries[i];
        if (e->minor_dirty) {
            memset(e->minor_bits, 0, e->num_words * sizeof(unsigned long long));
            e->minor_dirty = 0;
        }
        if (e->inc_dirty) {
            memset(e->inc_bits, 0, e->num_words * sizeof(unsigned long long));
            e->inc_dirty = 0;
        }
    }
}

static void gc_lc_cleanup_locked(void) {
    for (size_t i = 0; i < gc_lc_count; i++) {
        if (gc_lc_entries[i].minor_bits) free(gc_lc_entries[i].minor_bits);
        if (gc_lc_entries[i].inc_bits) free(gc_lc_entries[i].inc_bits);
    }
    if (gc_lc_entries) { free(gc_lc_entries); gc_lc_entries = NULL; }
    if (gc_lc_hash)    { free(gc_lc_hash); gc_lc_hash = NULL; }
    gc_lc_count = 0;
    gc_lc_cap = 0;
    gc_lc_hash_cap = 0;
}

static void gc_flush_thread_cards_locked(HphlThreadRoots* tr) {
    if (!tr || tr->card_count == 0) return;
    int also_inc = (gc_inc_state == GC_INC_MARKING || gc_inc_state == GC_INC_REMARK);
    for (size_t i = 0; i < tr->card_count; i++) {
        gc_lc_mark_card_locked(tr->card_buf[i].obj, tr->card_buf[i].card_idx, also_inc);
    }
    tr->card_count = 0;
}

static void gc_tls_card_push(void* obj, size_t card_idx) {
    HphlThreadRoots* tr = hphl_get_thread_roots();
    if (tr->card_count > 0) {
        GcTlsCardRec* prev = &tr->card_buf[tr->card_count - 1];
        if (prev->obj == obj && prev->card_idx == card_idx) return;
    }
    if (__builtin_expect(tr->card_count < GC_TLS_CARD_BUF_CAP, 1)) {
        tr->card_buf[tr->card_count].obj = obj;
        tr->card_buf[tr->card_count].card_idx = card_idx;
        tr->card_count++;
        return;
    }
    hphl_gc_lock();
    gc_flush_thread_cards_locked(tr);
    hphl_gc_unlock();
    tr->card_buf[tr->card_count].obj = obj;
    tr->card_buf[tr->card_count].card_idx = card_idx;
    tr->card_count++;
}

static void gc_lc_scan_minor_locked(void) {
    if (gc_lc_count == 0) return;
    int inc_active = (gc_inc_state == GC_INC_MARKING || gc_inc_state == GC_INC_REMARK);
    int need_compact = 0;
    for (size_t i = 0; i < gc_lc_count; i++) {
        GcLargeCardEntry* e = &gc_lc_entries[i];
        if (!e->minor_dirty) continue;
        if (!e->obj || !hasGCHdr(e->obj)) { e->minor_dirty = 0; need_compact = 1; continue; }
        unsigned long long* hdr = HPHL_HDR_PTR(e->obj);
        if ((hdr[0] & HPHL_HDR_GEN_BIT) == 0 || (hdr[0] & HPHL_HDR_DEAD_BIT)) {
            e->minor_dirty = 0;
            need_compact = 1;
            continue;
        }
        size_t total_slots = (size_t)hphl_hdr_size(hdr) / 8;
        int any_still_dirty = 0;
        for (size_t w = 0; w < e->num_words; w++) {
            unsigned long long bits = e->minor_bits[w];
            if (!bits) continue;
            unsigned long long keep = 0;
            while (bits) {
                int b = __builtin_ctzll(bits);
                bits &= bits - 1;
                size_t card_idx = (w << 6) + (size_t)b;
                size_t s0 = card_idx * GC_LARGE_CARD_SLOTS;
                size_t s1 = s0 + GC_LARGE_CARD_SLOTS;
                if (s1 > total_slots) s1 = total_slots;
                int saw_young = 0;
                if (s0 < s1) {
                    gc_scan_obj_range_ex(e->obj, s0, s1, visit_grey_minor, &saw_young,
                                         &gc_stat_objs_scanned, &gc_stat_slots_scanned);
                }
                if (saw_young) {
                    keep |= (1ULL << b);
                } else if (inc_active) {
                    e->inc_bits[w] |= (1ULL << b);
                    e->inc_dirty = 1;
                }
            }
            e->minor_bits[w] = keep;
            if (keep) any_still_dirty = 1;
        }
        e->minor_dirty = any_still_dirty;
    }
    if (need_compact) gc_lc_remove_dead_locked();
}

static void gc_lc_scan_inc_locked(int include_inc_bits) {
    if (gc_lc_count == 0) return;
    for (size_t i = 0; i < gc_lc_count; i++) {
        GcLargeCardEntry* e = &gc_lc_entries[i];
        if (!e->minor_dirty && !(include_inc_bits && e->inc_dirty)) continue;
        if (!e->obj || !hasGCHdr(e->obj)) continue;
        unsigned long long* hdr = HPHL_HDR_PTR(e->obj);
        if ((hdr[0] & HPHL_HDR_GEN_BIT) == 0 || (hdr[0] & HPHL_HDR_DEAD_BIT)) continue;
        size_t total_slots = (size_t)hphl_hdr_size(hdr) / 8;
        for (size_t w = 0; w < e->num_words; w++) {
            unsigned long long bits = e->minor_bits[w];
            if (include_inc_bits) {
                bits |= e->inc_bits[w];
                e->inc_bits[w] = 0;
            }
            while (bits) {
                int b = __builtin_ctzll(bits);
                bits &= bits - 1;
                size_t card_idx = (w << 6) + (size_t)b;
                size_t s0 = card_idx * GC_LARGE_CARD_SLOTS;
                size_t s1 = s0 + GC_LARGE_CARD_SLOTS;
                if (s1 > total_slots) s1 = total_slots;
                if (s0 < s1) {
                    gc_scan_obj_range_ex(e->obj, s0, s1, visit_inc_remark, NULL,
                                         &gc_stat_objs_scanned, &gc_stat_slots_scanned);
                }
            }
        }
        if (include_inc_bits) e->inc_dirty = 0;
    }
}

void hphl_gc_cards_scan(void) {
    if (!__atomic_load_n(&gc_cards_any_dirty, __ATOMIC_ACQUIRE)) return;
    int also_inc = (gc_inc_state == GC_INC_MARKING || gc_inc_state == GC_INC_REMARK);
    for (size_t i = 0; i < gc_count_old; i++) {
        void* p = gc_registered_old[i];
        if (!p) continue;
        unsigned long long* hdr = HPHL_HDR_PTR(p);
        if (hdr[0] & (HPHL_HDR_CARD_BIT | HPHL_HDR_DEAD_BIT | HPHL_HDR_NOSCAN_BIT)) continue;
        size_t sz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
        uintptr_t c0 = (uintptr_t)p / GC_CARD_SIZE;
        uintptr_t c1 = ((uintptr_t)p + (sz > 0 ? sz - 1 : 0)) / GC_CARD_SIZE;
        if (c1 - c0 >= GC_CARDS) c1 = c0 + GC_CARDS - 1;
        if (sz >= GC_LARGE_CARD_OBJ_THRESH) {
            for (uintptr_t c = c0; c <= c1; c++) {
                if (gc_cards[c & GC_CARDS_MASK]) {
                    uintptr_t lo = c * GC_CARD_SIZE;
                    uintptr_t hi = (c + 1) * GC_CARD_SIZE - 1;
                    size_t r0 = (lo > (uintptr_t)p) ? ((lo - (uintptr_t)p) >> GC_LARGE_CARD_SHIFT) : 0;
                    size_t r1 = (hi > (uintptr_t)p) ? ((hi - (uintptr_t)p) >> GC_LARGE_CARD_SHIFT) : 0;
                    for (size_t r = r0; r <= r1; r++) {
                        gc_lc_mark_card_locked(p, r, also_inc);
                    }
                }
            }
        } else {
            for (uintptr_t c = c0; c <= c1; c++) {
                if (gc_cards[c & GC_CARDS_MASK]) {
                    hphl_gc_rem_add(p);
                    break;
                }
            }
        }
    }
    memset(gc_cards, 0, sizeof(gc_cards));
    __atomic_store_n(&gc_cards_any_dirty, 0, __ATOMIC_RELEASE);
}

void hphl_write_barrier(void* old_obj, void* field_addr) {
    void* base = old_obj ? old_obj : field_addr;
    if (!base) return;
    if (old_obj && isPlausibleGC(old_obj) && is_address_writable((char*)old_obj - 8)) {
        unsigned long long* hdr = HPHL_HDR_PTR(old_obj);
        unsigned long long hw = __atomic_load_n(&hdr[0], __ATOMIC_RELAXED);
        if (__builtin_expect((hw & HPHL_HDR_MAGIC_MASK) == HPHL_HDR_MAGIC_BIT && !(hw & HPHL_HDR_DEAD_BIT), 1)) {
            if (__builtin_expect((hw & HPHL_HDR_GEN_BIT) == 0, 1)) return; /* objeto YOUNG: 0 custo! */
            size_t sz = (size_t)(hw & HPHL_HDR_SIZE_MASK);
            if (__builtin_expect(sz == 0 || sz > 0x40000000ULL, 0)) goto fallback_card;
            if (__builtin_expect(sz >= GC_LARGE_CARD_OBJ_THRESH, 0) &&
                field_addr &&
                (uintptr_t)field_addr >= (uintptr_t)old_obj &&
                (uintptr_t)field_addr < (uintptr_t)old_obj + sz) {
                size_t card_idx = ((uintptr_t)field_addr - (uintptr_t)old_obj) >> GC_LARGE_CARD_SHIFT;
                gc_tls_card_push(old_obj, card_idx);
                return;
            }
            /* Evita lock cmpxchg em escritas repetidas no mesmo objeto OLD já marcado! */
            if (__builtin_expect((hw & HPHL_HDR_CARD_BIT) != 0, 1)) return;
            if (!gc_try_set_card_bit(hdr)) return;
            gc_tls_rem_push(old_obj);
            return;
        }
    }
fallback_card:;
    void* target = field_addr ? field_addr : old_obj;
    if (!target) return;
    /* BUG-V2-043: Ignora stores em stack structs/globais fora do heap GC —
     * evita sujar card table falsamente e disparar scan O(old) em todo Minor GC! */
    uintptr_t tv = (uintptr_t)target;
    if (gc_heap_min > gc_heap_max || tv < gc_heap_min || tv > gc_heap_max) return;
    if (!gc_page_set_contains(tv & ~(uintptr_t)0xFFF)) return;
    size_t idx = (tv / GC_CARD_SIZE) & GC_CARDS_MASK;
    __atomic_store_n(&gc_cards[idx], 1, __ATOMIC_RELEASE);
    __atomic_store_n(&gc_cards_any_dirty, 1, __ATOMIC_RELEASE);
}

void hphl_write_barrier_slow(void* old_obj, void* field_addr) {
    if (!old_obj) return;
    unsigned long long* hdr = HPHL_HDR_PTR(old_obj);
    unsigned long long hw = __atomic_load_n(&hdr[0], __ATOMIC_RELAXED);
    if ((hw & HPHL_HDR_GEN_BIT) == 0) return;
    size_t sz = (size_t)(hw & HPHL_HDR_SIZE_MASK);
    if (__builtin_expect(sz >= GC_LARGE_CARD_OBJ_THRESH, 0) &&
        field_addr &&
        (uintptr_t)field_addr >= (uintptr_t)old_obj &&
        (uintptr_t)field_addr < (uintptr_t)old_obj + sz) {
        size_t card_idx = ((uintptr_t)field_addr - (uintptr_t)old_obj) >> GC_LARGE_CARD_SHIFT;
        gc_tls_card_push(old_obj, card_idx);
        return;
    }
    if (!gc_try_set_card_bit(hdr)) return;
    gc_tls_rem_push(old_obj);
}

/* =========================================================================
 * 10. STW Begin/End + Flush de Todos os TLABs/RemBufs + Init/Cleanup
 * ========================================================================= */
static void gc_mt_shutdown_pool(void);
static void gc_rc_cleanup_locked(void);
void hphl_gc_init(void);
void hphl_gc_cleanup(void);
void hphl_gc_cleanup_rem(void);
long long hphl_gc_minor(void);
long long hphl_gc_major(void);
long long hphl_gc_sweep(void);

static void gc_register_young_batch_locked(void** batch, size_t n) {
    if (n == 0) return;
    if (!gc_registered_young) hphl_gc_init();
    if (gc_count_young + n > gc_cap_young) {
        size_t new_cap = gc_cap_young ? gc_cap_young * 2 : GC_INIT_CAP;
        while (new_cap < gc_count_young + n) new_cap *= 2;
        void** nb = (void**)realloc(gc_registered_young, new_cap * sizeof(void*));
        if (!nb) { hphl_panic("gc_register: sem memoria (young tabela)"); return; }
        gc_registered_young = nb;
        gc_cap_young = new_cap;
        unsigned char* ab = (unsigned char*)realloc(gc_young_age, new_cap * sizeof(unsigned char));
        if (!ab) { hphl_panic("gc_register: sem memoria (young age)"); return; }
        gc_young_age = ab;
        gc_young_age_cap = new_cap;
    }
    memcpy(&gc_registered_young[gc_count_young], batch, n * sizeof(void*));
    memset(&gc_young_age[gc_count_young], 0, n * sizeof(unsigned char));
    gc_count_young += n;
    gc_total_alloc_objs += (long long)n;
    long long batch_bytes = 0;
    for (size_t bi = 0; bi < n; bi++) {
        void* bp = batch[bi];
        if (bp) batch_bytes += (long long)(HPHL_HDR_WORD(bp) & HPHL_HDR_SIZE_MASK) + 8LL;
    }
    gc_total_alloc_bytes += batch_bytes;
}

static void gc_register_old_locked(void* p) {
    if (!p) return;
    if (!gc_registered_old) hphl_gc_init();
    if (gc_count_old >= gc_cap_old) {
        size_t new_cap = gc_cap_old ? gc_cap_old * 2 : GC_INIT_CAP;
        void** nb = (void**)realloc(gc_registered_old, new_cap * sizeof(void*));
        if (!nb) { hphl_panic("gc_register_old: sem memoria"); return; }
        gc_registered_old = nb;
        gc_cap_old = new_cap;
    }
    gc_registered_old[gc_count_old++] = p;
}

/* Deve ser chamado sob hphl_gc_lock() */
static void hphl_gc_stw_begin(void) {
    HphlThreadRoots* self = hphl_get_thread_roots();
    if (gc_stw_owner == self) {
        gc_stw_depth++;
        return;
    }
#ifdef _WIN32
    /* Evita inversão de prioridade: se um worker BELOW_NORMAL disparar STW,
     * promove temporariamente para NORMAL para não prender a Main Thread! */
    int cur_prio = GetThreadPriority(GetCurrentThread());
    if (cur_prio != THREAD_PRIORITY_ERROR_RETURN && cur_prio < THREAD_PRIORITY_NORMAL) {
        gc_stw_saved_prio = cur_prio;
        gc_stw_boosted_prio = 1;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    } else {
        gc_stw_boosted_prio = 0;
    }
#endif
    gc_stw_owner = self;
    gc_stw_depth = 1;
    gc_bg_quiesce_enter();

    if (__atomic_load_n(&gc_thread_count, __ATOMIC_ACQUIRE) > 1) {
        long long stw_t0 = hphl_gc_now_ns();
        gc_stw_lock();
        __atomic_store_n(&gc_stw_requested, 1, __ATOMIC_SEQ_CST);
        gc_stw_unlock();

        /* Fase 1: spin curto lock-free (~40-80us) para workers atingirem safepoint inline */
        int all_stopped = 0;
        for (int spin = 0; spin < 4000; spin++) {
            int running_other = 0;
            for (HphlThreadRoots* tr = __atomic_load_n(&hphl_all_thread_roots, __ATOMIC_ACQUIRE); tr; tr = tr->next) {
                if (tr == self) continue;
                if (__atomic_load_n(&tr->gc_state, __ATOMIC_ACQUIRE) == HPHL_GC_RUNNING) {
                    running_other = 1;
                    break;
                }
            }
            if (!running_other) { all_stopped = 1; break; }
            gc_cpu_pause();
        }

        /* Fase 2: yields cooperativos (cede o núcleo sem cair no quantum 15.6ms do Windows) */
        if (!all_stopped) {
            for (int y = 0; y < 32; y++) {
#ifdef _WIN32
                SwitchToThread();
#else
                sched_yield();
#endif
                int running_other = 0;
                for (HphlThreadRoots* tr = __atomic_load_n(&hphl_all_thread_roots, __ATOMIC_ACQUIRE); tr; tr = tr->next) {
                    if (tr == self) continue;
                    if (__atomic_load_n(&tr->gc_state, __ATOMIC_ACQUIRE) == HPHL_GC_RUNNING) {
                        running_other = 1;
                        break;
                    }
                }
                if (!running_other) { all_stopped = 1; break; }
            }
        }

        if (!all_stopped) {
            gc_stw_lock();
            for (;;) {
                int running_other = 0;
                for (HphlThreadRoots* tr = hphl_all_thread_roots; tr; tr = tr->next) {
                    if (tr == self) continue;
                    int st = __atomic_load_n(&tr->gc_state, __ATOMIC_ACQUIRE);
                    if (st == HPHL_GC_RUNNING) {
                        running_other = 1;
                        break;
                    }
                }
                if (!running_other) break;
                gc_stw_wait_parked_ms(1);
            }
            gc_stw_unlock();
        }
        long long stw_dt = hphl_gc_now_ns() - stw_t0;
        if (stw_dt > 0) gc_stw_time_ns += stw_dt;
    }

    /* Todas as outras threads estão paradas/native/idle/exited: drena batches, rem_bufs, card_bufs e page-tables antigas. */
    for (HphlThreadRoots* tr = hphl_all_thread_roots; tr; tr = tr->next) {
        if (tr->tlab.batch_count > 0) {
            gc_register_young_batch_locked(tr->tlab.batch, tr->tlab.batch_count);
            tr->tlab.batch_count = 0;
        }
        if (tr->rem_count > 0) {
            gc_flush_thread_rem_locked(tr);
        }
        if (tr->card_count > 0) {
            gc_flush_thread_cards_locked(tr);
        }
    }
    gc_pt_retire_drain_stw();
#ifdef _WIN32
    /* Só invalida o cache de páginas se houve free() de bloco CRT não-VM desde o último STW! */
    if (__atomic_exchange_n(&gc_any_os_freed, 0, __ATOMIC_ACQ_REL) != 0) {
        gc_invalidate_page_cache();
    }
#endif
}

static void hphl_gc_stw_end(void) {
    if (gc_stw_depth <= 0) return;
    if (--gc_stw_depth > 0) return;
    gc_bg_quiesce_leave();
    gc_stw_owner = NULL;
    if (__atomic_load_n(&gc_stw_requested, __ATOMIC_ACQUIRE)) {
        gc_stw_lock();
        __atomic_store_n(&gc_stw_requested, 0, __ATOMIC_SEQ_CST);
        gc_stw_wake_resume();
        gc_stw_unlock();
    }
#ifdef _WIN32
    if (gc_stw_boosted_prio) {
        gc_stw_boosted_prio = 0;
        SetThreadPriority(GetCurrentThread(), gc_stw_saved_prio);
    }
#endif
}

/* Varre todos os roots (todas as threads + stacks + globals + concurrency) sob STW */
static void gc_scan_all_roots_stw(gc_visit_fn visit, void* ud) {
    HphlThreadRoots* self = hphl_get_thread_roots();
    int do_stack = gc_conservative_stack_check();

    for (HphlThreadRoots* tr = hphl_all_thread_roots; tr; tr = tr->next) {
        int st = tr->gc_state;
        if (st == HPHL_GC_EXITED) continue;
        if (tr->count > 0 && tr->roots) {
            size_t cnt = tr->count;
            for (size_t r = 0; r < cnt; r++) {
                gc_seed_root_with(tr->roots[r], visit, ud);
            }
        }
        /* Workers ociosos (HPHL_GC_IDLE) não têm tarefa nem raízes na pilha:
         * evita varrer pilhas mortas e previne false-pinning de chunks antigos! */
        if (do_stack && st != HPHL_GC_IDLE) {
            if (tr == self) {
                GcSavedRegs regs;
                void* lo = gc_capture_sp_and_regs(&regs);
                void* hi = (char*)lo + (1 << 20);
                void* base = tr->stack_base ? tr->stack_base : hphl_get_stack_base();
                if (base && hi > base) hi = base;
                if (hi > lo) gc_push_stack_words((void**)lo, (void**)hi, visit, ud);
            } else if (tr->safe_sp && tr->stack_base && tr->safe_sp < tr->stack_base) {
                void* lo = tr->safe_sp;
                void* hi = (char*)lo + (1 << 20);
                if (hi > tr->stack_base) hi = tr->stack_base;
                if (hi > lo) gc_push_stack_words((void**)lo, (void**)hi, visit, ud);
            }
        }
    }
    if (gc_perm_count > 0 && gc_roots_perm) {
        for (size_t r = 0; r < gc_perm_count; r++) {
            gc_seed_root_with(gc_roots_perm[r], visit, ud);
        }
    }
    if (hphl_gc_ext_root_scanner_hook) hphl_gc_ext_root_scanner_hook(visit, ud);
}

static void hphl_gc_telemetry_impl(long long* colls, long long* freed) {
    if (colls) *colls = hphl_gc_stats_collections();
    if (freed) *freed = hphl_gc_stats_freed();
}

static void gc_ensure_atexit(void) {
    static volatile long gc_atexit_registered = 0;
    if (__atomic_exchange_n(&gc_atexit_registered, 1, __ATOMIC_ACQ_REL) == 0) {
        hphl_telemetry_gc_hook = hphl_gc_telemetry_impl;
        hphl_gc_native_enter_hook = hphl_gc_enter_native;
        hphl_gc_native_leave_hook = hphl_gc_leave_native;
        hphl_gc_safepoint_hook = hphl_gc_safepoint_poll_slow;
        atexit(hphl_gc_cleanup);
    }
}

void hphl_gc_init(void) {
    gc_ensure_atexit();
    if (!gc_registered_young) {
        gc_registered_young = (void**)malloc(GC_INIT_CAP * sizeof(void*));
        if (!gc_registered_young) hphl_panic("gc: sem memoria para tabela");
        memset(gc_registered_young, 0, GC_INIT_CAP * sizeof(void*));
        gc_cap_young = GC_INIT_CAP;
    }
    if (!gc_young_age) {
        gc_young_age = (unsigned char*)malloc(GC_INIT_CAP * sizeof(unsigned char));
        if (!gc_young_age) hphl_panic("gc: sem memoria para idade");
        memset(gc_young_age, 0, GC_INIT_CAP);
        gc_young_age_cap = GC_INIT_CAP;
    }
    if (!gc_registered_old) {
        gc_registered_old = (void**)malloc(GC_INIT_CAP * sizeof(void*));
        if (!gc_registered_old) hphl_panic("gc: sem memoria para tabela");
        memset(gc_registered_old, 0, GC_INIT_CAP * sizeof(void*));
        gc_cap_old = GC_INIT_CAP;
    }
}

void hphl_gc_cleanup(void) {
    __atomic_store_n(&gc_is_shutting_down, 1, __ATOMIC_RELEASE);
    gc_bg_shutdown();
    gc_mt_shutdown_pool();
    hphl_gc_lock();
    if (gc_registered_young) { free(gc_registered_young); gc_registered_young = NULL; }
    if (gc_young_age)        { free(gc_young_age); gc_young_age = NULL; }
    if (gc_registered_old)   { free(gc_registered_old); gc_registered_old = NULL; }
    if (grey_list)           { free(grey_list); grey_list = NULL; }
    if (inc_grey_list)         { free(inc_grey_list); inc_grey_list = NULL; }
    if (inc_rescan_list)       { free(inc_rescan_list); inc_rescan_list = NULL; }
    if (inc_remark_young_list) { free(inc_remark_young_list); inc_remark_young_list = NULL; }
    if (gc_pt) {
        if (gc_pt->slots) free(gc_pt->slots);
        free(gc_pt);
        gc_pt = NULL;
    }
    gc_pt_retire_drain_stw();
    if (class_desc_table)      { free(class_desc_table); class_desc_table = NULL; }
    gc_rc_cleanup_locked();
    gc_lc_cleanup_locked();
    while (gc_tlab_blocks) {
        HphlArenaBlock* nxt = gc_tlab_blocks->next;
        gc_vm_free(gc_tlab_blocks, gc_tlab_blocks->pad);
        gc_tlab_blocks = nxt;
    }
    gc_young_age_cap = GC_INIT_CAP;
    grey_cap = GREY_INIT; grey_count = 0;
    inc_grey_cap = 0; inc_grey_count = 0;
    inc_scan_obj = NULL; inc_scan_slot = 0; inc_scan_total_slots = 0;
    inc_clear_idx = 0; inc_sweep_freed_large = 0;
    gc_young_marks_dirty = 0; gc_old_marks_dirty = 0;
    inc_rescan_cap = 0; inc_rescan_count = 0;
    inc_remark_young_cap = 0; inc_remark_young_count = 0;
    inc_remark_retries = 0;
    gc_inc_old_count_at_last_finish = 0;
    gc_inc_promoted_since_major = 0;
    gc_inc_state = GC_INC_IDLE;
    gc_page_len = 0;
    gc_page_tombstones = 0;
    class_desc_cap = 0; class_desc_count = 0;
    gc_cap_young = GC_INIT_CAP; gc_count_young = 0;
    gc_cap_old = GC_INIT_CAP; gc_count_old = 0;
    hphl_gc_unlock();
    hphl_gc_cleanup_rem();
}

void hphl_gc_cleanup_rem(void) {
    if (gc_remembered) { free(gc_remembered); gc_remembered = NULL; }
    if (gc_roots_perm) { free(gc_roots_perm); gc_roots_perm = NULL; }
    gc_rem_cap = GC_REM_INIT; gc_rem_count = 0;
    gc_perm_cap = 0; gc_perm_count = 0;
    hphl_gc_lock();
    HphlThreadRoots* tr = hphl_all_thread_roots;
    hphl_all_thread_roots = NULL;
    hphl_tls_tr = NULL;
    gc_thread_count = 0;
    hphl_gc_unlock();
    while (tr) {
        HphlThreadRoots* next = tr->next;
        if (tr->roots) free(tr->roots);
        if (tr->mark_stack) free(tr->mark_stack);
        free(tr);
        tr = next;
    }
}

/* =========================================================================
 * 11. Alocação TLAB (Lock-Free + Pré-Zerada) e Unregister O(1) (GC-004)
 * ========================================================================= */
static int gc_minor_count_since_major = 0;
static size_t gc_alloc_young_threshold = 0;
static int gc_in_collection = 0;
static int gc_disable_depth = 0;
static volatile size_t gc_pending_dead_old_bytes = 0;

static size_t gc_alloc_threshold(void) {
    if (gc_alloc_young_threshold) return gc_alloc_young_threshold;
    const char* env = getenv("HPHL_GC_ALLOC_THRESHOLD");
    if (env && *env) {
        long v = atol(env);
        gc_alloc_young_threshold = (v > 0) ? (size_t)v : 0;
    } else {
        gc_alloc_young_threshold = GC_ALLOC_YOUNG_DEFAULT;
    }
    return gc_alloc_young_threshold;
}

static volatile int gc_incremental_host = 0;

/* Chamado sob hphl_gc_lock() */
static inline void gc_maybe_collect_on_alloc_locked(void) {
    if (gc_disable_depth > 0 || gc_in_collection) return;
    size_t emerg_bytes = __atomic_load_n(&gc_incremental_host, __ATOMIC_RELAXED)
                         ? (256ULL * 1024 * 1024)
                         : (32ULL * 1024 * 1024);
    if (gc_pending_dead_old_bytes >= emerg_bytes) {
        size_t trig_bytes = gc_pending_dead_old_bytes;
        gc_pending_dead_old_bytes = 0;
        gc_emerg_count++;
        gc_in_collection = 1;
        if (gc_trace_env()) {
            fprintf(stderr, "[gc-emerg] major triggered on alloc! pending_dead_old=%zu MiB state=%d young=%zu old=%zu\n",
                    trig_bytes / (1024 * 1024), gc_inc_state, gc_count_young, gc_count_old);
        }
        hphl_gc_major();
        gc_minor_count_since_major = 0;
        gc_in_collection = 0;
        return;
    }
    if (gc_count_young < GC_ALLOC_YOUNG_DEFAULT) return;
    size_t thr = gc_alloc_threshold();
    if (thr == 0 || gc_count_young < thr) return;
    gc_in_collection = 1;
    gc_minor_count_since_major++;
    /* Se o host bombeia gc_step_us() por frame (Editor/Engine 144Hz+), nunca interrompe
     * o frame com um Major GC síncrono STW — deixa o ciclo incremental concluir em fatias! */
    int use_inc = __atomic_load_n(&gc_incremental_host, __ATOMIC_RELAXED) || (gc_inc_state != GC_INC_IDLE);
    if (!use_inc && gc_minor_count_since_major >= GC_MINOR_THRESHOLD &&
        (gc_inc_promoted_since_major >= 256 || gc_pending_dead_old_bytes >= (256ULL * 1024))) {
        hphl_gc_major();
        gc_minor_count_since_major = 0;
    } else {
        if (gc_minor_count_since_major >= GC_MINOR_THRESHOLD) {
            gc_minor_count_since_major = 0;
        }
        hphl_gc_minor();
    }
    gc_in_collection = 0;
}

static void* hphl_gc_alloc_slow_tr(HphlThreadRoots* tr, size_t aligned, int* out_zeroed) {
    hphl_gc_safepoint_poll();
    if (aligned > HPHL_TLAB_MAX_OBJ) {
        size_t map_sz = 0;
        void* mem = gc_vm_alloc(aligned, &map_sz);
        if (!mem) { hphl_panic("shared: sem memoria"); return NULL; }
        hphl_gc_lock();
        gc_track_heap_range_ex((uintptr_t)mem, (uintptr_t)mem + map_sz, 2);
        hphl_gc_unlock();
        if (out_zeroed) *out_zeroed = 1;
        return mem;
    }

    if (!tr) tr = hphl_get_thread_roots();

    /* Tenta reciclar bloco TLAB pré-faltado da thread auxiliar */
    HphlArenaBlock* blk = NULL;
    int prezeroed = 0;
    size_t map_sz = 0;
    gc_bg_ensure_started();
    gc_bg_lock();
    if (gc_prezero_head) {
        blk = gc_prezero_head;
        gc_prezero_head = blk->next;
        gc_prezero_count--;
        map_sz = blk->pad;
        prezeroed = 1;
        gc_bg_wake(); /* pede reposição em fundo */
    }
    gc_bg_unlock();

    if (!blk) {
        size_t req_sz = sizeof(HphlArenaBlock) + HPHL_TLAB_SIZE;
        blk = (HphlArenaBlock*)gc_vm_alloc(req_sz, &map_sz);
        if (!blk) {
            hphl_panic("tlab: sem memoria para novo bloco");
            return NULL;
        }
        blk->used = 0;
        blk->cap = map_sz - sizeof(HphlArenaBlock);
        blk->pad = map_sz;
        prezeroed = 1; /* VirtualAlloc / mmap já entrega páginas zeradas pelo OS! */
    }

    hphl_gc_lock();
    gc_track_heap_range_ex((uintptr_t)blk, (uintptr_t)blk + map_sz, 2);
    blk->next = gc_tlab_blocks;
    gc_tlab_blocks = blk;
    hphl_gc_unlock();

    tr->tlab.block = blk;
    tr->tlab.cursor = ((uintptr_t)(blk + 1) + 15) & ~(uintptr_t)15;
    tr->tlab.limit = (uintptr_t)blk + map_sz;
    tr->tlab.prezeroed = prezeroed;

    void* p = (void*)tr->tlab.cursor;
    tr->tlab.cursor += aligned;
    if (out_zeroed) *out_zeroed = prezeroed;
    return p;
}

void* hphl_gc_alloc_slow(size_t aligned) {
    return hphl_gc_alloc_slow_tr(NULL, aligned, NULL);
}

static inline void* hphl_gc_alloc_fast_tr(HphlThreadRoots* tr, size_t payload_sz, int* out_zeroed) {
    int b = tc_bin_for(payload_sz);
    if (__builtin_expect(b >= 0, 1)) {
        unsigned long long* hdr = tr->tlab.free_head[b];
        if (__builtin_expect(hdr != NULL, 1)) {
            tr->tlab.free_head[b] = (unsigned long long*)(uintptr_t)hdr[1];
            if (__builtin_expect(hphl_safe_env(), 0)) memset(hdr + 1, 0xCD, payload_sz);
            if (out_zeroed) *out_zeroed = 0;
            return (void*)hdr;
        }
        /* Tenta pegar lote reciclado do pool compartilhado antes de queimar novo TLAB */
        if (__builtin_expect(gc_shared_tlab_free[b] != NULL, 0)) {
            unsigned long long* batch = gc_shared_tlab_pop_batch(b, 64);
            if (batch) {
                tr->tlab.free_head[b] = (unsigned long long*)(uintptr_t)batch[1];
                if (__builtin_expect(hphl_safe_env(), 0)) memset(batch + 1, 0xCD, payload_sz);
                if (out_zeroed) *out_zeroed = 0;
                return (void*)batch;
            }
        }
        size_t bin_alloc_sz = (size_t)16 << b;
        if (__builtin_expect(tr->tlab.cursor + bin_alloc_sz <= tr->tlab.limit, 1)) {
            void* p = (void*)tr->tlab.cursor;
            tr->tlab.cursor += bin_alloc_sz;
            if (out_zeroed) *out_zeroed = tr->tlab.prezeroed;
            return p;
        }
        return hphl_gc_alloc_slow_tr(tr, bin_alloc_sz, out_zeroed);
    }
    size_t aligned = (payload_sz + 8 + 15) & ~15;
    return hphl_gc_alloc_slow_tr(tr, aligned, out_zeroed);
}

void* hphl_gc_alloc_fast(size_t nbytes) {
    size_t payload_sz = (nbytes > 8) ? (nbytes - 8) : 8;
    return hphl_gc_alloc_fast_tr(hphl_get_thread_roots(), payload_sz, NULL);
}

static void hphl_tlab_flush_batch_tr(HphlThreadRoots* tr) {
    hphl_gc_safepoint_poll();
    if (tr->tlab.batch_count == 0) return;
    hphl_gc_lock();
    if (!gc_registered_young) hphl_gc_init();
    if (tr->tlab.batch_count > 0) {
        gc_register_young_batch_locked(tr->tlab.batch, tr->tlab.batch_count);
        tr->tlab.batch_count = 0;
    }
    gc_maybe_collect_on_alloc_locked();
    hphl_gc_unlock();
}

static inline void hphl_gc_register_tr(HphlThreadRoots* tr, void* p) {
    if (__builtin_expect(tr->tlab.batch_count < HPHL_TLAB_BATCH, 1)) {
        tr->tlab.batch[tr->tlab.batch_count++] = p;
        return;
    }
    hphl_tlab_flush_batch_tr(tr);
    /* Se o flush disparou um Minor/Major GC, o scan conservador de pilha pode ter
     * marcado 'p' enquanto estava em registrador/stack fora de gc_registered_young. */
    HPHL_HDR_WORD(p) &= ~HPHL_HDR_MARK_BIT;
    tr->tlab.batch[tr->tlab.batch_count++] = p;
}

void hphl_gc_register(void* p) {
    if (!p) return;
    hphl_gc_register_tr(hphl_get_thread_roots(), p);
}

void hphl_gc_register_old(void* p) {
    if (!p) return;
    hphl_gc_lock();
    gc_track_heap_range((uintptr_t)p - 8, (uintptr_t)p + 8);
    gc_register_old_locked(p);
    gc_old_marks_dirty = 1;
    hphl_gc_unlock();
}

/* GC-004: Unregister O(1).
 * Retorna 1 se o objeto estava no batch local (removido imediatamente — caller
 * DEVE chamar hphl_tc_free agora), ou 0 se já estava em gc_registered_young/old
 * (marcado com HPHL_HDR_DEAD_BIT — sweep compactará e liberará em O(1) sem
 * risco de duplicata nem double-free!). */
static int hphl_gc_unregister_fast(void* p) {
    if (!p) return 0;
    HphlThreadRoots* tr = hphl_get_thread_roots();
    for (size_t i = tr->tlab.batch_count; i > 0; i--) {
        if (tr->tlab.batch[i - 1] == p) {
            tr->tlab.batch[i - 1] = tr->tlab.batch[--tr->tlab.batch_count];
            return 1;
        }
    }
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    unsigned long long old_w = __atomic_load_n(&hdr[0], __ATOMIC_RELAXED);
    if (old_w & HPHL_HDR_DEAD_BIT) return 0;
    unsigned long long new_w = (old_w & ~(HPHL_HDR_MAGIC_BIT | HPHL_HDR_MARK_BIT)) | HPHL_HDR_DEAD_BIT;
    __atomic_store_n(&hdr[0], new_w, __ATOMIC_RELEASE);
    if (old_w & HPHL_HDR_GEN_BIT) {
        __atomic_fetch_add(&gc_pending_dead_old_bytes, (size_t)(old_w & HPHL_HDR_SIZE_MASK), __ATOMIC_RELAXED);
    }
    return 0;
}

void hphl_gc_unregister(void* p) {
    (void)hphl_gc_unregister_fast(p);
}

/* =========================================================================
 * 12. Verificador de Invariantes (HPHL_GC_VERIFY=1)
 * ========================================================================= */
static int gc_verify_env(void) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("HPHL_GC_VERIFY");
        v = (e && *e && e[0] != '0') ? 1 : (hphl_safe_env() ? 1 : 0);
    }
    return v;
}

static void gc_verify_fail(const char* what, void* p, size_t i, int hgen) {
    fprintf(stderr, "[gc-verify] VIOLACAO %s: obj=%p table_i=%zu hdr_gen=%d young=%zu old=%zu\n",
            what, p, i, hgen, gc_count_young, gc_count_old);
    hphl_panic("gc_verify: invariante quebrado (ver stderr)");
}

static void hphl_gc_verify_tables(void) {
    if (!gc_verify_env()) return;
    size_t total = gc_count_young + gc_count_old;
    size_t scap = 64;
    while (scap < total * 2 + 16) scap *= 2;
    void** sset = (void**)calloc(scap, sizeof(void*));
    if (!sset) return;
    size_t smask = scap - 1;
    for (size_t i = 0; i < total; i++) {
        void* p = (i < gc_count_young) ? gc_registered_young[i] : gc_registered_old[i - gc_count_young];
        if (!p) continue; /* NULL permitido durante sweep incremental */
        size_t h = ((uintptr_t)p >> 3) & smask;
        while (sset[h] != NULL) {
            if (sset[h] == p) { free(sset); gc_verify_fail("dup-table-entry", p, i, -1); return; }
            h = (h + 1) & smask;
        }
        sset[h] = p;
    }
    free(sset);

    for (size_t i = 0; i < gc_count_young; i++) {
        void* p = gc_registered_young[i];
        if (!p) continue;
        if (!is_address_readable(HPHL_HDR_PTR(p))) { gc_verify_fail("young-hdr-ilegivel", p, i, -1); return; }
        unsigned long long* hdr = HPHL_HDR_PTR(p);
        if (hdr[0] & HPHL_HDR_DEAD_BIT) continue;
        if ((hdr[0] & HPHL_HDR_MAGIC_MASK) != HPHL_HDR_MAGIC_BIT) { gc_verify_fail("young-sem-magic", p, i, -1); return; }
        if (hphl_hdr_gen(hdr) != 0) { gc_verify_fail("young-com-hdr-gen-1", p, i, 1); return; }
        if (!gc_young_marks_dirty && hphl_hdr_mark(hdr)) { gc_verify_fail("young-mark-sujo", p, i, 0); return; }
    }
    for (size_t i = 0; i < gc_count_old; i++) {
        void* p = gc_registered_old[i];
        if (!p) continue;
        if (!is_address_readable(HPHL_HDR_PTR(p))) { gc_verify_fail("old-hdr-ilegivel", p, i, -1); return; }
        unsigned long long* hdr = HPHL_HDR_PTR(p);
        if (hdr[0] & HPHL_HDR_DEAD_BIT) continue;
        if ((hdr[0] & HPHL_HDR_MAGIC_MASK) != HPHL_HDR_MAGIC_BIT) { gc_verify_fail("old-sem-magic", p, i, -1); return; }
        if (hphl_hdr_gen(hdr) != 1) { gc_verify_fail("old-com-hdr-gen-0", p, i, 0); return; }
        if (!gc_old_marks_dirty && gc_inc_state == GC_INC_IDLE && hphl_hdr_mark(hdr)) { gc_verify_fail("old-mark-sujo", p, i, 1); return; }
    }
}

/* =========================================================================
 * 13. Pool Paralelo de Mark/Sweep (Win32 + POSIX pthread — GC-006)
 * ========================================================================= */
#define HPHL_GC_MT_MAX_WORKERS  8
#define HPHL_GC_MT_CLEAR_THRESH 65536
#define HPHL_GC_MT_SWEEP_THRESH 131072
#define HPHL_GC_MT_MARK_THRESH  8192

static inline int hphl_hdr_try_mark_atomic(unsigned long long* hdr) {
    unsigned long long old_val = __atomic_load_n(&hdr[0], __ATOMIC_RELAXED);
    for (;;) {
        if (old_val & HPHL_HDR_MARK_BIT) return 0;
        if (__atomic_compare_exchange_n(&hdr[0], &old_val, old_val | HPHL_HDR_MARK_BIT,
                                        1, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return 1;
        }
    }
}

typedef enum {
    GC_MT_NONE        = 0,
    GC_MT_CLEAR_MARKS = 1,
    GC_MT_MARK_MAJOR  = 2,
    GC_MT_MARK_MINOR  = 3,
    GC_MT_SWEEP_YOUNG = 4,
    GC_MT_SWEEP_OLD   = 5
} GcMtTaskKind;

typedef struct {
    void** grey;
    size_t grey_count;
    size_t grey_cap;
    void** promoted;
    size_t promo_count;
    size_t promo_cap;
    void** dead_ptrs;
    size_t* dead_szs;
    size_t dead_count;
    size_t dead_cap;
    unsigned long long* tlab_free_head[HPHL_TC_BIN_MAX];
    unsigned long long* tlab_free_tail[HPHL_TC_BIN_MAX];
    size_t slice_start;
    size_t slice_surv;
    long long freed;
    size_t objs_scanned;
    size_t slots_scanned;
} GcMtWorker;

static GcMtWorker gc_mt_w[HPHL_GC_MT_MAX_WORKERS];
static int gc_mt_workers = 0;
static int gc_mt_inited = 0;
static volatile long gc_mt_shutdown = 0;
static volatile long gc_mt_init_lock = 0;
static volatile long gc_mt_pending = 0;
static volatile int gc_mt_task = GC_MT_NONE;
static volatile long gc_grey_spin = 0;
static volatile long gc_active_workers = 0;

static void** gc_mt_clear_arr = NULL;
static size_t gc_mt_clear_n = 0;
static size_t gc_mt_sweep_n = 0;
static int gc_mt_has_roots = 0;
static int gc_mt_promo_age = GC_PROMO_AGE;
static int gc_mt_age_inc = 1;
static int gc_mt_nofree = 0;

#ifdef _WIN32
static HANDLE gc_mt_work_events[HPHL_GC_MT_MAX_WORKERS];
static HANDLE gc_mt_done_event = NULL;
static HANDLE gc_mt_threads[HPHL_GC_MT_MAX_WORKERS];
#else
static pthread_mutex_t gc_mt_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  gc_mt_cv_work = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  gc_mt_cv_done = PTHREAD_COND_INITIALIZER;
static pthread_t       gc_mt_threads[HPHL_GC_MT_MAX_WORKERS];
static unsigned long   gc_mt_epoch = 0;
#endif

static inline void gc_spin_lock(volatile long* lck) {
    while (__atomic_exchange_n(lck, 1, __ATOMIC_ACQUIRE) != 0) {
        gc_cpu_pause();
    }
}
static inline void gc_spin_unlock(volatile long* lck) {
    __atomic_store_n(lck, 0, __ATOMIC_RELEASE);
}

static inline void gc_mt_w_grey_push(GcMtWorker* w, void* p) {
    if (w->grey_count >= w->grey_cap) {
        size_t nc = w->grey_cap ? w->grey_cap * 2 : 256;
        void** nb = (void**)realloc(w->grey, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_mt_grey: sem memoria"); return; }
        w->grey = nb;
        w->grey_cap = nc;
    }
    w->grey[w->grey_count++] = p;
}

static inline void gc_mt_w_promo_push(GcMtWorker* w, void* p) {
    if (w->promo_count >= w->promo_cap) {
        size_t nc = w->promo_cap ? w->promo_cap * 2 : 256;
        void** nb = (void**)realloc(w->promoted, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_mt_promo: sem memoria"); return; }
        w->promoted = nb;
        w->promo_cap = nc;
    }
    w->promoted[w->promo_count++] = p;
}

static inline void gc_mt_w_dead_push(GcMtWorker* w, void* p, size_t sz) {
    if (w->dead_count >= w->dead_cap) {
        size_t nc = w->dead_cap ? w->dead_cap * 2 : 256;
        void** nb = (void**)realloc(w->dead_ptrs, nc * sizeof(void*));
        size_t* sb = (size_t*)realloc(w->dead_szs, nc * sizeof(size_t));
        if (!nb || !sb) { hphl_panic("gc_mt_dead: sem memoria"); return; }
        w->dead_ptrs = nb;
        w->dead_szs = sb;
        w->dead_cap = nc;
    }
    w->dead_ptrs[w->dead_count] = p;
    w->dead_szs[w->dead_count] = sz;
    w->dead_count++;
}

static int gc_mt_visit_child_major(void* cand, void* ud) {
    if (!cand || !hasGCHdr(cand)) return 0;
    unsigned long long* hdr = HPHL_HDR_PTR(cand);
    if (hphl_hdr_try_mark_atomic(hdr)) {
        if (!(hdr[0] & HPHL_HDR_NOSCAN_BIT)) {
            gc_mt_w_grey_push((GcMtWorker*)ud, cand);
        }
    }
    return 0;
}

static int gc_mt_visit_child_minor(void* cand, void* ud) {
    if (!cand || !hasGCHdr(cand)) return 0;
    unsigned long long* hdr = HPHL_HDR_PTR(cand);
    if (hdr[0] & HPHL_HDR_GEN_BIT) return 0; /* GC-001: para em OLD! */
    if (hphl_hdr_try_mark_atomic(hdr)) {
        if (!(hdr[0] & HPHL_HDR_NOSCAN_BIT)) {
            gc_mt_w_grey_push((GcMtWorker*)ud, cand);
        }
    }
    return 0;
}

static void gc_mt_exec_task(int wid, int task) {
    GcMtWorker* w = &gc_mt_w[wid];
    if (task == GC_MT_CLEAR_MARKS) {
        size_t n = gc_mt_clear_n;
        size_t start = (n * (size_t)wid) / (size_t)gc_mt_workers;
        size_t end = (n * (size_t)(wid + 1)) / (size_t)gc_mt_workers;
        for (size_t i = start; i < end; i++) {
            void* p = gc_mt_clear_arr[i];
            if (!p) continue;
            HPHL_HDR_WORD(p) &= ~HPHL_HDR_MARK_BIT;
        }
        return;
    }
    if (task == GC_MT_MARK_MAJOR || task == GC_MT_MARK_MINOR) {
        gc_visit_fn visitor = (task == GC_MT_MARK_MINOR) ? gc_mt_visit_child_minor : gc_mt_visit_child_major;
        w->objs_scanned = 0;
        w->slots_scanned = 0;
        int am_active = 1;
        for (;;) {
            size_t steps = 0;
            while (w->grey_count > 0 && steps < 64) {
                void* p = w->grey[--w->grey_count];
                gc_scan_obj_ex(p, visitor, w, &w->objs_scanned, &w->slots_scanned);
                steps++;
            }
            if (w->grey_count >= 128 &&
                __atomic_load_n(&grey_count, __ATOMIC_RELAXED) < (size_t)gc_mt_workers * 32) {
                gc_spin_lock(&gc_grey_spin);
                size_t give = w->grey_count / 2;
                if (give > 0) {
                    if (grey_count + give > grey_cap) {
                        size_t nc = grey_cap ? grey_cap : 64;
                        while (nc < grey_count + give) nc *= 2;
                        void** nb = (void**)realloc(grey_list, nc * sizeof(void*));
                        if (nb) { grey_list = nb; grey_cap = nc; }
                        else { give = 0; }
                    }
                    if (give > 0) {
                        memcpy(&grey_list[grey_count], &w->grey[w->grey_count - give], give * sizeof(void*));
                        w->grey_count -= give;
                        __atomic_store_n(&grey_count, grey_count + give, __ATOMIC_RELEASE);
                    }
                }
                gc_spin_unlock(&gc_grey_spin);
            }
            if (w->grey_count == 0) {
                gc_spin_lock(&gc_grey_spin);
                if (grey_count > 0) {
                    size_t take = (grey_count + (size_t)gc_mt_workers - 1) / (size_t)gc_mt_workers;
                    if (take > 64) take = 64;
                    if (take > grey_count) take = grey_count;
                    size_t nc = grey_count - take;
                    for (size_t k = 0; k < take; k++) gc_mt_w_grey_push(w, grey_list[nc + k]);
                    __atomic_store_n(&grey_count, nc, __ATOMIC_RELEASE);
                    gc_spin_unlock(&gc_grey_spin);
                    continue;
                }
                if (am_active) {
                    __atomic_fetch_sub(&gc_active_workers, 1, __ATOMIC_ACQ_REL);
                    am_active = 0;
                }
                gc_spin_unlock(&gc_grey_spin);
                while (!am_active) {
                    long act = __atomic_load_n(&gc_active_workers, __ATOMIC_ACQUIRE);
                    size_t rem = __atomic_load_n(&grey_count, __ATOMIC_ACQUIRE);
                    if (act == 0 && rem == 0) return;
                    if (rem > 0) {
                        gc_spin_lock(&gc_grey_spin);
                        if (grey_count > 0) {
                            __atomic_fetch_add(&gc_active_workers, 1, __ATOMIC_ACQ_REL);
                            am_active = 1;
                            size_t take = (grey_count + (size_t)gc_mt_workers - 1) / (size_t)gc_mt_workers;
                            if (take > 64) take = 64;
                            if (take > grey_count) take = grey_count;
                            size_t nc = grey_count - take;
                            for (size_t k = 0; k < take; k++) gc_mt_w_grey_push(w, grey_list[nc + k]);
                            __atomic_store_n(&grey_count, nc, __ATOMIC_RELEASE);
                        }
                        gc_spin_unlock(&gc_grey_spin);
                    } else {
                        gc_cpu_pause();
                    }
                }
            }
        }
    }
    if (task == GC_MT_SWEEP_YOUNG) {
        size_t n = gc_mt_sweep_n;
        size_t start = (n * (size_t)wid) / (size_t)gc_mt_workers;
        size_t end = (n * (size_t)(wid + 1)) / (size_t)gc_mt_workers;
        w->slice_start = start;
        size_t surv = 0;
        w->promo_count = 0;
        w->dead_count = 0;
        w->freed = 0;
        for (int b = 0; b < HPHL_TC_BIN_MAX; b++) {
            w->tlab_free_head[b] = NULL;
            w->tlab_free_tail[b] = NULL;
        }
        for (size_t read_idx = start; read_idx < end; read_idx++) {
            void* p = gc_registered_young[read_idx];
            if (!p) continue;
            unsigned long long* hdr = HPHL_HDR_PTR(p);
            int alive = gc_obj_alive_after_mark(hdr, gc_mt_has_roots);
            if (!alive) {
                size_t deadSz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
                if (!gc_mt_nofree) {
                    if (hdr[0] & HPHL_HDR_TLAB_BIT) {
                        int b = tc_bin_for(deadSz);
                        if (__builtin_expect(b >= 0, 1)) {
                            hdr[0] = HPHL_HDR_TLAB_BIT;
                            hdr[1] = (unsigned long long)(uintptr_t)w->tlab_free_head[b];
                            w->tlab_free_head[b] = hdr;
                            if (!w->tlab_free_tail[b]) w->tlab_free_tail[b] = hdr;
                        } else {
                            hdr[0] = HPHL_HDR_TLAB_BIT;
                        }
                    } else {
                        gc_mt_w_dead_push(w, p, deadSz);
                    }
                }
                w->freed++;
            } else {
                unsigned char age = (unsigned char)(gc_young_age[read_idx] + gc_mt_age_inc);
                if (gc_mt_age_inc && (int)age >= gc_mt_promo_age) {
                    hphl_hdr_set_gen(hdr, 1);
                    gc_mt_w_promo_push(w, p);
                } else {
                    hdr[0] &= ~HPHL_HDR_MARK_BIT;
                    if (start + surv != read_idx) gc_registered_young[start + surv] = p;
                    gc_young_age[start + surv] = age;
                    surv++;
                }
            }
        }
        w->slice_surv = surv;
        return;
    }
    if (task == GC_MT_SWEEP_OLD) {
        size_t n = gc_mt_sweep_n;
        size_t start = (n * (size_t)wid) / (size_t)gc_mt_workers;
        size_t end = (n * (size_t)(wid + 1)) / (size_t)gc_mt_workers;
        w->slice_start = start;
        size_t surv = 0;
        w->dead_count = 0;
        w->freed = 0;
        for (int b = 0; b < HPHL_TC_BIN_MAX; b++) {
            w->tlab_free_head[b] = NULL;
            w->tlab_free_tail[b] = NULL;
        }
        for (size_t read_idx = start; read_idx < end; read_idx++) {
            void* p = gc_registered_old[read_idx];
            if (!p) continue;
            unsigned long long* hdr = HPHL_HDR_PTR(p);
            int alive = gc_obj_alive_after_mark(hdr, gc_mt_has_roots);
            if (!alive) {
                size_t deadSz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
                hdr[0] &= ~HPHL_HDR_CARD_BIT;
                if (hdr[0] & HPHL_HDR_TLAB_BIT) {
                    int b = tc_bin_for(deadSz);
                    if (__builtin_expect(b >= 0, 1)) {
                        hdr[0] = HPHL_HDR_TLAB_BIT;
                        hdr[1] = (unsigned long long)(uintptr_t)w->tlab_free_head[b];
                        w->tlab_free_head[b] = hdr;
                        if (!w->tlab_free_tail[b]) w->tlab_free_tail[b] = hdr;
                    } else {
                        hdr[0] = HPHL_HDR_TLAB_BIT;
                    }
                } else {
                    gc_mt_w_dead_push(w, p, deadSz);
                }
                w->freed++;
            } else {
                hdr[0] &= ~HPHL_HDR_MARK_BIT;
                if (start + surv != read_idx) gc_registered_old[start + surv] = p;
                surv++;
            }
        }
        w->slice_surv = surv;
        return;
    }
}

#ifdef _WIN32
static DWORD WINAPI gc_mt_worker_entry(LPVOID param) {
    int wid = (int)(intptr_t)param;
    for (;;) {
        DWORD res = WaitForSingleObject(gc_mt_work_events[wid], INFINITE);
        if (res != WAIT_OBJECT_0) break;
        if (__atomic_load_n(&gc_mt_shutdown, __ATOMIC_ACQUIRE)) return 0;
        gc_mt_exec_task(wid, gc_mt_task);
        if (_InterlockedDecrement(&gc_mt_pending) == 0) SetEvent(gc_mt_done_event);
    }
    return 0;
}
#else
static void* gc_mt_worker_entry(void* param) {
    int wid = (int)(intptr_t)param;
    unsigned long seen = 0;
    for (;;) {
        pthread_mutex_lock(&gc_mt_mtx);
        while (!gc_mt_shutdown && gc_mt_epoch == seen) {
            pthread_cond_wait(&gc_mt_cv_work, &gc_mt_mtx);
        }
        if (gc_mt_shutdown) { pthread_mutex_unlock(&gc_mt_mtx); return NULL; }
        seen = gc_mt_epoch;
        int task = gc_mt_task;
        pthread_mutex_unlock(&gc_mt_mtx);

        gc_mt_exec_task(wid, task);

        if (__atomic_sub_fetch(&gc_mt_pending, 1, __ATOMIC_ACQ_REL) == 0) {
            pthread_mutex_lock(&gc_mt_mtx);
            pthread_cond_signal(&gc_mt_cv_done);
            pthread_mutex_unlock(&gc_mt_mtx);
        }
    }
    return NULL;
}
#endif

static int gc_mt_ensure_pool(void) {
    if (__builtin_expect(gc_mt_inited, 1)) return gc_mt_workers;
    gc_spin_lock(&gc_mt_init_lock);
    if (gc_mt_inited) { gc_spin_unlock(&gc_mt_init_lock); return gc_mt_workers; }
    int target = 4;
    const char* env = getenv("HPHL_GC_THREADS");
    if (env && *env) target = atoi(env);
    else {
        target = gc_num_cpus();
        if (target > 4) target = 4; /* 4 workers evita wake convoy de 8 threads Windows */
    }
    if (target < 1) target = 1;
    if (target > HPHL_GC_MT_MAX_WORKERS) target = HPHL_GC_MT_MAX_WORKERS;
    gc_mt_workers = target;
    if (target > 1) {
#ifdef _WIN32
        gc_mt_done_event = CreateEventA(NULL, FALSE, FALSE, NULL);
        for (int i = 1; i < target; i++) {
            gc_mt_work_events[i] = CreateEventA(NULL, FALSE, FALSE, NULL);
            gc_mt_threads[i] = CreateThread(NULL, 0, gc_mt_worker_entry, (LPVOID)(intptr_t)i, 0, NULL);
            if (!gc_mt_threads[i]) { gc_mt_workers = i; break; }
        }
#else
        for (int i = 1; i < target; i++) {
            if (pthread_create(&gc_mt_threads[i], NULL, gc_mt_worker_entry, (void*)(intptr_t)i) != 0) {
                gc_mt_workers = i;
                break;
            }
        }
#endif
    }
    gc_mt_inited = 1;
    gc_spin_unlock(&gc_mt_init_lock);
    return gc_mt_workers;
}

static void gc_mt_run(int task) {
    int wcount = gc_mt_ensure_pool();
    if (wcount <= 1) { gc_mt_exec_task(0, task); return; }
#ifdef _WIN32
    gc_mt_task = task;
    ResetEvent(gc_mt_done_event);
    _InterlockedExchange(&gc_mt_pending, (long)(wcount - 1));
    for (int i = 1; i < wcount; i++) SetEvent(gc_mt_work_events[i]);
    gc_mt_exec_task(0, task);
    while (_InterlockedCompareExchange(&gc_mt_pending, 0, 0) > 0) {
        WaitForSingleObject(gc_mt_done_event, INFINITE);
    }
#else
    pthread_mutex_lock(&gc_mt_mtx);
    gc_mt_task = task;
    __atomic_store_n(&gc_mt_pending, (long)(wcount - 1), __ATOMIC_RELEASE);
    gc_mt_epoch++;
    pthread_cond_broadcast(&gc_mt_cv_work);
    pthread_mutex_unlock(&gc_mt_mtx);
    gc_mt_exec_task(0, task);
    pthread_mutex_lock(&gc_mt_mtx);
    while (__atomic_load_n(&gc_mt_pending, __ATOMIC_ACQUIRE) > 0) {
        pthread_cond_wait(&gc_mt_cv_done, &gc_mt_mtx);
    }
    pthread_mutex_unlock(&gc_mt_mtx);
#endif
}

static void gc_mt_shutdown_pool(void) {
    if (gc_mt_inited && gc_mt_workers > 1) {
#ifdef _WIN32
        __atomic_store_n(&gc_mt_shutdown, 1, __ATOMIC_RELEASE);
        for (int i = 1; i < gc_mt_workers; i++) {
            if (gc_mt_work_events[i]) SetEvent(gc_mt_work_events[i]);
        }
        for (int i = 1; i < gc_mt_workers; i++) {
            if (gc_mt_threads[i]) { WaitForSingleObject(gc_mt_threads[i], 1000); CloseHandle(gc_mt_threads[i]); gc_mt_threads[i] = NULL; }
            if (gc_mt_work_events[i]) { CloseHandle(gc_mt_work_events[i]); gc_mt_work_events[i] = NULL; }
        }
        if (gc_mt_done_event) { CloseHandle(gc_mt_done_event); gc_mt_done_event = NULL; }
#else
        pthread_mutex_lock(&gc_mt_mtx);
        gc_mt_shutdown = 1;
        pthread_cond_broadcast(&gc_mt_cv_work);
        pthread_mutex_unlock(&gc_mt_mtx);
        for (int i = 1; i < gc_mt_workers; i++) pthread_join(gc_mt_threads[i], NULL);
#endif
    }
    for (int i = 0; i < HPHL_GC_MT_MAX_WORKERS; i++) {
        if (gc_mt_w[i].grey)      { free(gc_mt_w[i].grey);      gc_mt_w[i].grey = NULL; }
        if (gc_mt_w[i].promoted)  { free(gc_mt_w[i].promoted);  gc_mt_w[i].promoted = NULL; }
        if (gc_mt_w[i].dead_ptrs) { free(gc_mt_w[i].dead_ptrs); gc_mt_w[i].dead_ptrs = NULL; }
        if (gc_mt_w[i].dead_szs)  { free(gc_mt_w[i].dead_szs);  gc_mt_w[i].dead_szs = NULL; }
    }
    gc_mt_inited = 0;
    gc_mt_workers = 0;
    gc_mt_shutdown = 0;
}

/* Verifica se um objeto recem-promovido realmente aponta para algum objeto YOUNG (gen==0).
 * Para objetos grandes (>= 4 KiB), marca apenas os cards 128B exatos que apontam para YOUNG. */
static void gc_register_promoted_rem_locked(void* p, unsigned long long* hdr) {
    if (hdr[0] & (HPHL_HDR_NOSCAN_BIT | HPHL_HDR_DEAD_BIT)) return;
    size_t sz = (size_t)hphl_hdr_size(hdr);
    size_t slots = sz / 8;
    if (slots == 0) return;
    int is_large = (sz >= GC_LARGE_CARD_OBJ_THRESH);
    unsigned long long* fields = (unsigned long long*)p;
    int cid = hphl_hdr_class_id(hdr);
    ClassDescEntry* cd = (cid > 0) ? get_class_desc(cid) : NULL;
    if (cd && cd->bitmap) {
        int nb = cd->nbytes;
        size_t bm_slots = (size_t)nb * 8;
        size_t bm_end = (slots < bm_slots) ? slots : bm_slots;
        for (int by = 0; by < nb; by++) {
            unsigned int mask = cd->bitmap[by];
            if (!mask) continue;
            size_t base = (size_t)by << 3;
            while (mask) {
                int tz = __builtin_ctz(mask);
                size_t s = base + (size_t)tz;
                if (s >= bm_end) break;
                void* c = (void*)(uintptr_t)fields[s];
                if (c && hasGCHdr(c) && ((HPHL_HDR_WORD(c) & HPHL_HDR_GEN_BIT) == 0)) {
                    if (is_large) {
                        gc_lc_mark_card_locked(p, s / GC_LARGE_CARD_SLOTS, 0);
                    } else {
                        hphl_gc_rem_add(p);
                        return;
                    }
                }
                mask &= mask - 1;
            }
        }
        for (size_t s = bm_slots; s < slots; s++) {
            void* c = (void*)(uintptr_t)fields[s];
            if (c && hasGCHdr(c) && ((HPHL_HDR_WORD(c) & HPHL_HDR_GEN_BIT) == 0)) {
                if (is_large) {
                    gc_lc_mark_card_locked(p, s / GC_LARGE_CARD_SLOTS, 0);
                } else {
                    hphl_gc_rem_add(p);
                    return;
                }
            }
        }
    } else {
        for (size_t s = 0; s < slots; s++) {
            void* c = (void*)(uintptr_t)fields[s];
            if (c && hasGCHdr(c) && ((HPHL_HDR_WORD(c) & HPHL_HDR_GEN_BIT) == 0)) {
                if (is_large) {
                    gc_lc_mark_card_locked(p, s / GC_LARGE_CARD_SLOTS, 0);
                } else {
                    hphl_gc_rem_add(p);
                    return;
                }
            }
        }
    }
}

static inline void gc_on_promote_old_locked(void* p) {
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    /* Limpa o MARK_BIT residual do Minor GC antes de integrar na geração OLD:
     * (1) mantém invariante MARK_BIT==0 quando GC_INC_IDLE (zero-clear);
     * (2) permite que inc_grey_push(p) realmente enfileire p se GC_INC_MARKING/REMARK! */
    hdr[0] &= ~HPHL_HDR_MARK_BIT;
    gc_register_old_locked(p);
    gc_inc_promoted_since_major++;
    gc_register_promoted_rem_locked(p, hdr);
    if (gc_inc_state == GC_INC_MARKING || gc_inc_state == GC_INC_REMARK) {
        inc_grey_push(p);
    } else if (gc_inc_state == GC_INC_SWEEPING) {
        hphl_hdr_set_mark(hdr, 1);
    }
}

static long long gc_mt_run_sweep_young(size_t init_y, int has_roots, int age_inc, int promo_age, int nofree) {
    gc_mt_sweep_n = init_y;
    gc_mt_has_roots = has_roots;
    gc_mt_age_inc = age_inc;
    gc_mt_promo_age = promo_age;
    gc_mt_nofree = nofree;
    gc_mt_run(GC_MT_SWEEP_YOUNG);

    long long freed = 0;
    size_t write_idx = gc_mt_w[0].slice_surv;
    for (int wid = 1; wid < gc_mt_workers; wid++) {
        size_t cnt = gc_mt_w[wid].slice_surv;
        if (cnt > 0) {
            size_t src = gc_mt_w[wid].slice_start;
            if (write_idx != src) {
                memmove(&gc_registered_young[write_idx], &gc_registered_young[src], cnt * sizeof(void*));
                memmove(&gc_young_age[write_idx], &gc_young_age[src], cnt * sizeof(unsigned char));
            }
            write_idx += cnt;
        }
    }
    gc_count_young = write_idx;

    HphlThreadRoots* self = hphl_get_thread_roots();
    int multi_thread = (__atomic_load_n(&gc_thread_count, __ATOMIC_RELAXED) > 1);
    for (int wid = 0; wid < gc_mt_workers; wid++) {
        GcMtWorker* w = &gc_mt_w[wid];
        freed += w->freed;
        for (int b = 0; b < HPHL_TC_BIN_MAX; b++) {
            if (w->tlab_free_tail[b]) {
                if (multi_thread && wid > 0) {
                    gc_shared_tlab_push_list(b, w->tlab_free_head[b], w->tlab_free_tail[b]);
                } else {
                    w->tlab_free_tail[b][1] = (unsigned long long)(uintptr_t)self->tlab.free_head[b];
                    self->tlab.free_head[b] = w->tlab_free_head[b];
                }
            }
        }
        if (!nofree) {
            for (size_t j = 0; j < w->dead_count; j++) {
                hphl_tc_free(w->dead_ptrs[j], w->dead_szs[j]);
            }
        }
        for (size_t j = 0; j < w->promo_count; j++) {
            gc_on_promote_old_locked(w->promoted[j]);
        }
    }
    return freed;
}

static long long gc_mt_run_sweep_old(size_t init_o, int has_roots) {
    gc_mt_sweep_n = init_o;
    gc_mt_has_roots = has_roots;
    gc_mt_run(GC_MT_SWEEP_OLD);

    long long freed = 0;
    size_t write_idx = gc_mt_w[0].slice_surv;
    for (int wid = 1; wid < gc_mt_workers; wid++) {
        size_t cnt = gc_mt_w[wid].slice_surv;
        if (cnt > 0) {
            size_t src = gc_mt_w[wid].slice_start;
            if (write_idx != src) {
                memmove(&gc_registered_old[write_idx], &gc_registered_old[src], cnt * sizeof(void*));
            }
            write_idx += cnt;
        }
    }
    gc_count_old = write_idx;

    HphlThreadRoots* self = hphl_get_thread_roots();
    int multi_thread = (__atomic_load_n(&gc_thread_count, __ATOMIC_RELAXED) > 1);
    for (int wid = 0; wid < gc_mt_workers; wid++) {
        GcMtWorker* w = &gc_mt_w[wid];
        freed += w->freed;
        for (int b = 0; b < HPHL_TC_BIN_MAX; b++) {
            if (w->tlab_free_tail[b]) {
                if (multi_thread && wid > 0) {
                    gc_shared_tlab_push_list(b, w->tlab_free_head[b], w->tlab_free_tail[b]);
                } else {
                    w->tlab_free_tail[b][1] = (unsigned long long)(uintptr_t)self->tlab.free_head[b];
                    self->tlab.free_head[b] = w->tlab_free_head[b];
                }
            }
        }
        for (size_t j = 0; j < w->dead_count; j++) {
            hphl_tc_free(w->dead_ptrs[j], w->dead_szs[j]);
        }
    }
    return freed;
}

static void hphl_gc_drain_grey_ex(int is_minor) {
    gc_visit_fn visitor = is_minor ? visit_grey_minor : visit_grey;
    while (grey_count > 0 && grey_count < HPHL_GC_MT_MARK_THRESH) {
        void* p = grey_pop();
        gc_scan_obj(p, visitor, NULL);
    }
    if (grey_count >= HPHL_GC_MT_MARK_THRESH && gc_mt_ensure_pool() > 1) {
        int wcount = gc_mt_workers;
        for (int i = 0; i < wcount; i++) gc_mt_w[i].grey_count = 0;
        for (size_t i = 0; i < grey_count; i++) {
            gc_mt_w_grey_push(&gc_mt_w[i % (size_t)wcount], grey_list[i]);
        }
        grey_count = 0;
        gc_active_workers = (long)wcount;
        gc_mt_run(is_minor ? GC_MT_MARK_MINOR : GC_MT_MARK_MAJOR);
        for (int i = 0; i < wcount; i++) {
            gc_stat_objs_scanned += gc_mt_w[i].objs_scanned;
            gc_stat_slots_scanned += gc_mt_w[i].slots_scanned;
        }
        return;
    }
    while (grey_count > 0) {
        void* p = grey_pop();
        gc_scan_obj(p, visitor, NULL);
    }
}

static inline void hphl_gc_clear_marks_array(void** arr, size_t n) {
    if (n >= HPHL_GC_MT_CLEAR_THRESH && gc_mt_ensure_pool() > 1) {
        gc_mt_clear_arr = arr;
        gc_mt_clear_n = n;
        gc_mt_run(GC_MT_CLEAR_MARKS);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        void* p = arr[i];
        if (!p) continue;
        HPHL_HDR_WORD(p) &= ~HPHL_HDR_MARK_BIT;
    }
}

static void gc_log_optional(const char* kind, long long dt_ms, long long freed,
                            size_t y, size_t o, long long cards_us, long long clear_us,
                            long long stack_us, long long rem_us, long long grey_us, long long sweep_us) {
    const char* log_path = getenv("HPHL_GC_LOG_FILE");
    if (!log_path || !*log_path) return;
    FILE* gf = fopen(log_path, "a");
    if (!gf) return;
    fprintf(gf, "[gc] %s dt_ms=%lld freed=%lld young=%zu old=%zu vq=%zu (cards=%lldus clear=%lldus stack=%lldus rem=%lldus grey=%lldus sweep=%lldus objs=%zu slots=%zu)\n",
            kind, dt_ms, freed, y, o, gc_vq_calls,
            cards_us, clear_us, stack_us, rem_us, grey_us, sweep_us,
            gc_stat_objs_scanned, gc_stat_slots_scanned);
    fclose(gf);
}

/* =========================================================================
 * 14. GC-001: Minor GC Verdadeiramente Geracional O(young + remembered)
 * ========================================================================= */
long long hphl_gc_minor(void) {
    hphl_gc_lock();
    long long t0 = hphl_gc_now_ns();
    int dotrace = gc_trace_env();

    hphl_gc_stw_begin();
    long long t_stw = hphl_gc_now_ns();
    hphl_gc_verify_tables();
    hphl_gc_cards_scan();
    long long t_cards = hphl_gc_now_ns();

    gc_stat_objs_scanned = 0;
    gc_stat_slots_scanned = 0;
    grey_clear();

    /* GC-001: Limpa SOMENTE marks da geração YOUNG se sujos (zero-clear quando já limpos no sweep anterior)! */
    if (gc_young_marks_dirty) {
        hphl_gc_clear_marks_array(gc_registered_young, gc_count_young);
    }
    gc_young_marks_dirty = 1;
    long long t_clear = hphl_gc_now_ns();

    /* Raízes de todas as threads + stacks + globais + concorrência (parando em OLD) */
    gc_scan_all_roots_stw(visit_grey_minor, NULL);
    long long t_stack = hphl_gc_now_ns();

    /* Varre remembered set (objetos pequenos) e compacta: mantém OLD enquanto ainda apontar para YOUNG! */
    size_t rem_write = 0;
    for (size_t i = 0; i < gc_rem_count; i++) {
        void* p = gc_remembered[i];
        if (!p || !hasGCHdr(p)) continue;
        unsigned long long* hdr = HPHL_HDR_PTR(p);
        if ((hdr[0] & HPHL_HDR_GEN_BIT) == 0 || (hdr[0] & HPHL_HDR_DEAD_BIT)) {
            hdr[0] &= ~HPHL_HDR_CARD_BIT;
            continue;
        }
        int saw_young = 0;
        gc_scan_obj(p, visit_grey_minor, &saw_young);
        if (saw_young) {
            gc_remembered[rem_write++] = p;
        } else {
            if (gc_inc_state == GC_INC_MARKING || gc_inc_state == GC_INC_REMARK) {
                gc_inc_rescan_push(p);
            }
            hdr[0] &= ~HPHL_HDR_CARD_BIT;
        }
    }
    gc_rem_count = rem_write;
    long long t_rem_small = hphl_gc_now_ns();
    /* Varre APENAS os cards 128B sujos dos objetos grandes OLD (>= 4 KiB) */
    gc_lc_scan_minor_locked();
    long long t_rem = hphl_gc_now_ns();

    /* Drena frontier YOUNG (paralelo quando grande) */
    hphl_gc_drain_grey_ex(1);
    long long t_grey = hphl_gc_now_ns();

    /* Sweep YOUNG + promoção por idade */
    if (gc_profile_env() && __atomic_load_n(&gc_incremental_host, __ATOMIC_RELAXED)) {
        static int prof_calls = 0;
        prof_calls++;
        if (prof_calls == 20 || prof_calls == 60 || prof_calls == 100) {
            typedef struct { size_t sz; int cid; int noscan; int cnt; } ProfBin;
            ProfBin bins[64];
            int nbins = 0;
            for (size_t ri = 0; ri < gc_count_young; ri++) {
                void* p = gc_registered_young[ri];
                if (!p) continue;
                unsigned long long* h = HPHL_HDR_PTR(p);
                size_t sz = (size_t)(h[0] & HPHL_HDR_SIZE_MASK);
                int cid = hphl_hdr_class_id(h);
                int ns = (h[0] & HPHL_HDR_NOSCAN_BIT) ? 1 : 0;
                int found = 0;
                for (int b = 0; b < nbins; b++) {
                    if (bins[b].sz == sz && bins[b].cid == cid && bins[b].noscan == ns) {
                        bins[b].cnt++;
                        found = 1;
                        break;
                    }
                }
                if (!found && nbins < 64) {
                    bins[nbins].sz = sz; bins[nbins].cid = cid; bins[nbins].noscan = ns; bins[nbins].cnt = 1;
                    nbins++;
                }
            }
            for (int a = 0; a < nbins; a++) {
                for (int b = a + 1; b < nbins; b++) {
                    if (bins[b].cnt > bins[a].cnt) { ProfBin tmp = bins[a]; bins[a] = bins[b]; bins[b] = tmp; }
                }
            }
            fprintf(stderr, "[gc-prof #%d] young=%zu old=%zu pending_old_kb=%zu inc_st=%d rem=%zu top:\n",
                    prof_calls, gc_count_young, gc_count_old, (size_t)(gc_pending_dead_old_bytes / 1024), gc_inc_state, gc_rem_count);
            for (int b = 0; b < nbins && b < 12; b++) {
                fprintf(stderr, "  #%d cnt=%d sz=%zu cid=%d noscan=%d\n", b, bins[b].cnt, bins[b].sz, bins[b].cid, bins[b].noscan);
            }
        }
    }
    long long freed = 0;
    size_t initial_young = gc_count_young;
    int has_roots = (gc_total_roots_count() + gc_perm_count) > 0;
    if (initial_young >= HPHL_GC_MT_SWEEP_THRESH && !hphl_safe_env() && gc_mt_ensure_pool() > 1) {
        freed = gc_mt_run_sweep_young(initial_young, has_roots, 1, gc_promo_age(), gc_nofree_env());
    } else {
        size_t write_idx = 0;
        int promo_thr = gc_promo_age();
        int nofree = gc_nofree_env();
        for (size_t read_idx = 0; read_idx < initial_young; read_idx++) {
            if (read_idx + 8 < initial_young && gc_registered_young[read_idx + 8]) {
                __builtin_prefetch((char*)gc_registered_young[read_idx + 8] - 8, 1, 0);
            }
            void* p = gc_registered_young[read_idx];
            if (!p) continue;
            unsigned long long* hdr = HPHL_HDR_PTR(p);
            int alive = gc_obj_alive_after_mark(hdr, has_roots);
            if (!alive) {
                size_t deadSz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
                if (!nofree) hphl_tc_free(p, deadSz);
                freed++;
            } else {
                unsigned char age = (unsigned char)(gc_young_age[read_idx] + 1);
                if ((int)age >= promo_thr) {
                    hphl_hdr_set_gen(hdr, 1);
                    gc_on_promote_old_locked(p);
                } else {
                    hdr[0] &= ~HPHL_HDR_MARK_BIT;
                    if (write_idx != read_idx) gc_registered_young[write_idx] = p;
                    gc_young_age[write_idx] = age;
                    write_idx++;
                }
            }
        }
        gc_count_young = write_idx;
    }
    gc_young_marks_dirty = 0;

    gc_collections++;
    gc_minor_count++;
    gc_total_freed += freed;
    gc_last_freed = freed;
    long long t_sweep_end = hphl_gc_now_ns();
    long long dt = t_sweep_end - t0;
    if (dt > 0) gc_minor_time_ns += dt;
    if (dt > gc_max_pause_ns) gc_max_pause_ns = dt;

    hphl_gc_stw_end();

    if (dotrace) {
        fprintf(stderr, "[gc] minor end freed=%lld young=%zu old=%zu rem=%zu lc=%zu pending_old_kb=%zu inc_st=%d vq=%zu dt_ms=%lld (stw=%lldus cards=%lldus clear=%lldus stack=%lldus rem=%lldus[sm=%lldus lc=%lldus] grey=%lldus sweep=%lldus objs=%zu slots=%zu)\n",
                freed, gc_count_young, gc_count_old, gc_rem_count, gc_lc_count,
                (size_t)(gc_pending_dead_old_bytes / 1024), gc_inc_state, gc_vq_calls, dt / 1000000,
                (t_stw - t0) / 1000, (t_cards - t_stw) / 1000, (t_clear - t_cards) / 1000, (t_stack - t_clear) / 1000,
                (t_rem - t_stack) / 1000, (t_rem_small - t_stack) / 1000, (t_rem - t_rem_small) / 1000,
                (t_grey - t_rem) / 1000, (t_sweep_end - t_grey) / 1000,
                gc_stat_objs_scanned, gc_stat_slots_scanned);
        gc_log_optional("minor", dt / 1000000, freed, gc_count_young, gc_count_old,
                        (t_cards - t0) / 1000, (t_clear - t_cards) / 1000, (t_stack - t_clear) / 1000,
                        (t_rem - t_stack) / 1000, (t_grey - t_rem) / 1000, (t_sweep_end - t_grey) / 1000);
    }
    hphl_gc_unlock();
    return freed;
}

/* =========================================================================
 * 15. GC-005: Major GC Incremental com Frame-Pacing (hphl_gc_step_us)
 * ========================================================================= */
static void gc_compact_remembered_dead_old_locked(int has_roots) {
    size_t w = 0;
    for (size_t i = 0; i < gc_rem_count; i++) {
        void* p = gc_remembered[i];
        if (!p || !hasGCHdr(p)) continue;
        unsigned long long* hdr = HPHL_HDR_PTR(p);
        if (gc_obj_alive_after_mark(hdr, has_roots)) {
            gc_remembered[w++] = p;
        } else {
            hdr[0] &= ~HPHL_HDR_CARD_BIT;
        }
    }
    gc_rem_count = w;
}

/* Avança marcação incremental OLD em fatias estritas: objetos pequenos em lotes de 32
 * e objetos grandes (> 512 slots, ex.: list->items de 100k) em fatias de 512 slots.
 * Retorna 1 quando a fronteira completa (inc_scan_obj + inc_grey_count) zerou. */
static int gc_inc_mark_step_locked(long long deadline) {
    while (inc_scan_obj != NULL || inc_grey_count > 0) {
        if (inc_scan_obj != NULL) {
            void* p = inc_scan_obj;
            size_t next_slot = inc_scan_slot + GC_INC_SLICE_SLOTS;
            if (next_slot > inc_scan_total_slots) next_slot = inc_scan_total_slots;
            if (is_address_readable(p) && !(HPHL_HDR_WORD(p) & (HPHL_HDR_DEAD_BIT | HPHL_HDR_NOSCAN_BIT))) {
                gc_scan_obj_range_ex(p, inc_scan_slot, next_slot, visit_inc_old, NULL,
                                     &gc_stat_objs_scanned, &gc_stat_slots_scanned);
            } else {
                next_slot = inc_scan_total_slots;
            }
            inc_scan_slot = next_slot;
            if (inc_scan_slot >= inc_scan_total_slots) {
                inc_scan_obj = NULL;
                inc_scan_slot = 0;
                inc_scan_total_slots = 0;
            }
            if (hphl_gc_now_ns() >= deadline) return 0;
            continue;
        }
        int batch = 16;
        while (inc_grey_count > 0 && batch-- > 0) {
            void* p = inc_grey_list[--inc_grey_count];
            if (!p || !hasGCHdr(p)) continue;
            unsigned long long* hdr = HPHL_HDR_PTR(p);
            if (hdr[0] & (HPHL_HDR_DEAD_BIT | HPHL_HDR_NOSCAN_BIT)) continue;
            size_t slots = (size_t)hphl_hdr_size(hdr) / 8;
            if (slots > GC_INC_SLICE_SLOTS) {
                inc_scan_obj = p;
                inc_scan_slot = 0;
                inc_scan_total_slots = slots;
                break;
            }
            gc_scan_obj(p, visit_inc_old, NULL);
        }
        if (hphl_gc_now_ns() >= deadline) return 0;
    }
    return 1;
}

static int hphl_gc_step_us_impl(int budget_us, long long t0) {
    if (budget_us <= 0) return (gc_inc_state == GC_INC_IDLE) ? 1 : 0;
    __atomic_store_n(&gc_incremental_host, 1, __ATOMIC_RELAXED);

    hphl_gc_lock();
    if (gc_disable_depth > 0 || gc_in_collection) {
        int done = (gc_inc_state == GC_INC_IDLE) ? 1 : 0;
        hphl_gc_unlock();
        return done;
    }

    /* Escala suavemente o orçamento incremental se o lixo OLD acumulado crescer
     * (evita qualquer acúmulo até o breaker de emergência em sessões longas de 10k+ frames). */
    long long eff_budget_us = (long long)budget_us;
    if (gc_pending_dead_old_bytes >= (32ULL * 1024 * 1024)) {
        if (eff_budget_us < 1000LL) eff_budget_us = 1000LL;
    } else if (gc_pending_dead_old_bytes >= (16ULL * 1024 * 1024)) {
        if (eff_budget_us < 650LL) eff_budget_us = 650LL;
    }
    long long deadline = t0 + eff_budget_us * 1000LL;

    /* Frame-Paced Proactive Minor GC: drena geração YOUNG pequena (~32k objs em <0.9ms!)
     * na Main Thread no fim do frame, ANTES que workers atinjam 262k no meio do ECS/DrawList! */
    size_t thr = gc_alloc_threshold();
    size_t soft_young = (thr >= 65536) ? (thr / 8) : 16384;
    if (soft_young > 32768) soft_young = 32768;
    if (thr > 0 && gc_count_young >= soft_young) {
        gc_in_collection = 1;
        hphl_gc_minor();
        gc_in_collection = 0;
        long long after_minor = hphl_gc_now_ns();
        if (after_minor >= deadline) {
            /* Nunca deixa o Major GC incremental morrer de fome atrás de Minor GCs repetidos:
             * se um ciclo incremental está ativo ou há >= 4 MiB de OLD morto, garante fatia de 150us. */
            if (gc_inc_state != GC_INC_IDLE || gc_pending_dead_old_bytes >= (4ULL * 1024 * 1024)) {
                deadline = after_minor + 150000LL;
            } else {
                hphl_gc_unlock();
                return 1;
            }
        }
    }

    if (gc_inc_state == GC_INC_IDLE) {
        /* Só inicia ciclo Major incremental quando OLD realmente cresceu ou acumulou lixo
         * (evita reiniciar ciclo Major a cada 256 promoções durante streaming contínuo!). */
        if (gc_count_old == 0) {
            hphl_gc_unlock();
            return 1;
        }
        if (gc_inc_promoted_since_major < 4096 &&
            gc_pending_dead_old_bytes < (2ULL * 1024 * 1024) &&
            gc_count_old <= gc_inc_old_count_at_last_finish + 4096) {
            hphl_gc_unlock();
            return 1;
        }
        if (gc_old_marks_dirty) {
            inc_clear_idx = 0;
            gc_inc_state = GC_INC_CLEARING;
        }
    }

    if (gc_inc_state == GC_INC_CLEARING) {
        while (inc_clear_idx < gc_count_old) {
            size_t end = inc_clear_idx + 512;
            if (end > gc_count_old) end = gc_count_old;
            for (; inc_clear_idx < end; inc_clear_idx++) {
                void* p = gc_registered_old[inc_clear_idx];
                if (p) HPHL_HDR_WORD(p) &= ~HPHL_HDR_MARK_BIT;
            }
            if (hphl_gc_now_ns() >= deadline && inc_clear_idx < gc_count_old) {
                hphl_gc_unlock();
                return 0;
            }
        }
        gc_old_marks_dirty = 0;
        gc_inc_state = GC_INC_IDLE;
        if (hphl_gc_now_ns() >= deadline) {
            hphl_gc_unlock();
            return 0;
        }
    }

    if (gc_inc_state == GC_INC_IDLE) {
        hphl_gc_stw_begin();
        hphl_gc_cards_scan();
        /* Zero-clear: todos os objetos OLD já estão com MARK_BIT == 0 (limpos no sweep/promoção). */
        gc_old_marks_dirty = 1;
        inc_grey_count = 0;
        inc_scan_obj = NULL;
        inc_scan_slot = 0;
        inc_scan_total_slots = 0;
        inc_rescan_count = 0;
        inc_remark_young_count = 0;
        inc_remark_retries = 0;
        inc_cycle_freed = 0;
        inc_sweep_freed_large = 0;
        /* Inicia o grafo OLD apenas a partir das raízes + young alcançáveis das raízes;
         * arestas old->young->old (remembered set / large cards) são drenadas em GC_INC_REMARK. */
        gc_scan_all_roots_stw(visit_inc_remark, NULL);
        gc_inc_drain_live_young_locked();
        gc_inc_state = GC_INC_MARKING;
        hphl_gc_stw_end();
        if (hphl_gc_now_ns() >= deadline) {
            hphl_gc_unlock();
            return 0;
        }
    }

    if (gc_inc_state == GC_INC_MARKING) {
        gc_bg_quiesce_enter();
        int mark_done = gc_inc_mark_step_locked(deadline);
        gc_bg_quiesce_leave();
        if (!mark_done) {
            hphl_gc_unlock();
            return 0;
        }
        gc_inc_state = GC_INC_REMARK;
        if (hphl_gc_now_ns() >= deadline) {
            hphl_gc_unlock();
            return 0;
        }
    }

    if (gc_inc_state == GC_INC_REMARK) {
        hphl_gc_stw_begin();
        hphl_gc_cards_scan();
        inc_remark_young_count = 0;
        /* BUG-V2-043: Traça SOMENTE objetos YOUNG vivos alcançáveis de roots/remembered/rescan/cards
         * (O(live_young + dirty_cards) em vez de O(gc_count_young + large_arrays)!). */
        gc_scan_all_roots_stw(visit_inc_remark, NULL);
        for (size_t i = 0; i < gc_rem_count; i++) {
            void* p = gc_remembered[i];
            if (p && hasGCHdr(p)) gc_scan_obj(p, visit_inc_remark, NULL);
        }
        for (size_t i = 0; i < inc_rescan_count; i++) {
            void* p = inc_rescan_list[i];
            if (p && hasGCHdr(p)) gc_scan_obj(p, visit_inc_remark, NULL);
        }
        inc_rescan_count = 0;
        gc_lc_scan_inc_locked(1);
        gc_inc_drain_live_young_locked();

        /* Drena frontier descoberto no remark com fatia garantida (>= 250us pós-scan)
         * evitando loop de 16 retries que culminava em remark ilimitado sob STW! */
        long long post_scan_now = hphl_gc_now_ns();
        long long rem_deadline = post_scan_now + 250000LL;
        if (deadline > rem_deadline) rem_deadline = deadline;
        if (inc_remark_retries >= 64) rem_deadline = 0x7fffffffffffffffLL;
        if (!gc_inc_mark_step_locked(rem_deadline)) {
            inc_remark_retries++;
            gc_inc_state = GC_INC_MARKING;
            hphl_gc_stw_end();
            hphl_gc_unlock();
            return 0;
        }

        inc_has_roots = (gc_total_roots_count() + gc_perm_count) > 0;
        gc_compact_remembered_dead_old_locked(inc_has_roots);
        inc_sweep_read_idx = 0;
        inc_sweep_write_idx = 0;
        inc_remark_retries = 0;
        gc_inc_state = GC_INC_SWEEPING;
        hphl_gc_stw_end();
        if (hphl_gc_now_ns() >= deadline) {
            hphl_gc_unlock();
            return 0;
        }
    }

    if (gc_inc_state == GC_INC_SWEEPING) {
        while (inc_sweep_read_idx < gc_count_old) {
            size_t chunk_end = inc_sweep_read_idx + 128;
            if (chunk_end > gc_count_old) chunk_end = gc_count_old;
            for (; inc_sweep_read_idx < chunk_end; inc_sweep_read_idx++) {
                void* p = gc_registered_old[inc_sweep_read_idx];
                if (!p) continue;
                unsigned long long* hdr = HPHL_HDR_PTR(p);
                int alive = gc_obj_alive_after_mark(hdr, inc_has_roots);
                if (!alive) {
                    size_t deadSz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
                    if (deadSz >= GC_LARGE_CARD_OBJ_THRESH) inc_sweep_freed_large = 1;
                    hdr[0] &= ~HPHL_HDR_CARD_BIT;
                    gc_registered_old[inc_sweep_read_idx] = NULL;
                    hphl_tc_free(p, deadSz);
                    inc_cycle_freed++;
                } else {
                    hdr[0] &= ~HPHL_HDR_MARK_BIT;
                    if (inc_sweep_write_idx != inc_sweep_read_idx) {
                        gc_registered_old[inc_sweep_write_idx] = p;
                        gc_registered_old[inc_sweep_read_idx] = NULL;
                    }
                    inc_sweep_write_idx++;
                }
            }
            if (hphl_gc_now_ns() >= deadline && inc_sweep_read_idx < gc_count_old) {
                hphl_gc_unlock();
                return 0;
            }
        }
        gc_count_old = inc_sweep_write_idx;
        if (inc_sweep_freed_large) {
            gc_lc_remove_dead_locked();
            inc_sweep_freed_large = 0;
        }
        gc_old_marks_dirty = 0;
        gc_collections++;
        gc_inc_major_count++;
        gc_total_freed += inc_cycle_freed;
        gc_last_freed = inc_cycle_freed;
        gc_pending_dead_old_bytes = 0;
        gc_inc_old_count_at_last_finish = gc_count_old;
        gc_inc_promoted_since_major = 0;
        gc_minor_count_since_major = 0;
        gc_inc_state = GC_INC_IDLE;
        hphl_gc_unlock();
        return 1;
    }

    hphl_gc_unlock();
    return 1;
}

int hphl_gc_step_us(int budget_us) {
    long long t0 = hphl_gc_now_ns();
    long long minor_before = __atomic_load_n(&gc_minor_time_ns, __ATOMIC_RELAXED);
    int res = hphl_gc_step_us_impl(budget_us, t0);
    long long minor_after = __atomic_load_n(&gc_minor_time_ns, __ATOMIC_RELAXED);
    long long dt = (hphl_gc_now_ns() - t0) - (minor_after - minor_before);
    if (dt > 0) gc_inc_step_time_ns += dt;
    return res;
}

/* =========================================================================
 * 16. Major GC Completo (hphl_gc_sweep / hphl_gc_major / hphl_gc_pressure)
 * ========================================================================= */
long long hphl_gc_sweep(void) {
    hphl_gc_lock();
    long long t0 = hphl_gc_now_ns();
    int dotrace = getenv("HPHL_GC_TRACE") ? 1 : 0;

    hphl_gc_stw_begin();
    /* Cancela eventual ciclo incremental parcial — faremos mark+sweep completo */
    if (gc_inc_state != GC_INC_IDLE) gc_old_marks_dirty = 1;
    gc_inc_state = GC_INC_IDLE;
    inc_grey_count = 0;
    inc_scan_obj = NULL;
    inc_scan_slot = 0;
    inc_scan_total_slots = 0;
    inc_rescan_count = 0;
    gc_pending_dead_old_bytes = 0;

    size_t total = gc_count_all();
    if (dotrace) {
        fprintf(stderr, "[gc] sweep(major) start young=%zu old=%zu roots=%zu\n",
                gc_count_young, gc_count_old, gc_total_roots_count());
    }
    if (total == 0) {
        hphl_gc_stw_end();
        hphl_gc_unlock();
        return 0;
    }

    if (gc_young_marks_dirty) hphl_gc_clear_marks_array(gc_registered_young, gc_count_young);
    if (gc_old_marks_dirty)   hphl_gc_clear_marks_array(gc_registered_old, gc_count_old);
    gc_young_marks_dirty = 1;
    gc_old_marks_dirty = 1;
    grey_clear();

    gc_scan_all_roots_stw(visit_grey, NULL);
    hphl_gc_drain_grey_ex(0);

    long long freed = 0;
    int has_roots = (gc_total_roots_count() + gc_perm_count) > 0;

    /* Limpa remembered set e cards; após major, refazemos rem para old->young se necessário */
    for (size_t i = 0; i < gc_rem_count; i++) {
        void* p = gc_remembered[i];
        if (p && hasGCHdr(p)) HPHL_HDR_WORD(p) &= ~HPHL_HDR_CARD_BIT;
    }
    gc_rem_count = 0;
    hphl_gc_cards_clear();

    size_t init_y = gc_count_young;
    if (init_y >= HPHL_GC_MT_SWEEP_THRESH && !hphl_safe_env() && gc_mt_ensure_pool() > 1) {
        freed += gc_mt_run_sweep_young(init_y, has_roots, 0, 9999999, 0);
    } else {
        size_t write_y = 0;
        for (size_t read_y = 0; read_y < init_y; read_y++) {
            void* p = gc_registered_young[read_y];
            if (!p) continue;
            unsigned long long* hdr = HPHL_HDR_PTR(p);
            int alive = gc_obj_alive_after_mark(hdr, has_roots);
            if (!alive) {
                size_t deadSz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
                hphl_tc_free(p, deadSz);
                freed++;
            } else {
                hdr[0] &= ~HPHL_HDR_MARK_BIT;
                if (write_y != read_y) {
                    gc_registered_young[write_y] = p;
                    gc_young_age[write_y] = gc_young_age[read_y];
                }
                write_y++;
            }
        }
        gc_count_young = write_y;
    }

    size_t init_o = gc_count_old;
    if (init_o >= HPHL_GC_MT_SWEEP_THRESH && !hphl_safe_env() && gc_mt_ensure_pool() > 1) {
        freed += gc_mt_run_sweep_old(init_o, has_roots);
    } else {
        size_t write_o = 0;
        for (size_t read_o = 0; read_o < init_o; read_o++) {
            void* p = gc_registered_old[read_o];
            if (!p) continue;
            unsigned long long* hdr = HPHL_HDR_PTR(p);
            int alive = gc_obj_alive_after_mark(hdr, has_roots);
            if (!alive) {
                size_t deadSz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
                hdr[0] &= ~HPHL_HDR_CARD_BIT;
                hphl_tc_free(p, deadSz);
                freed++;
            } else {
                hdr[0] &= ~HPHL_HDR_MARK_BIT;
                if (write_o != read_o) gc_registered_old[write_o] = p;
                write_o++;
            }
        }
        gc_count_old = write_o;
    }
    gc_young_marks_dirty = 0;
    gc_old_marks_dirty = 0;
    gc_lc_reset_all_locked();

    /* Reconstroi remembered set / cards para qualquer old vivo que ainda aponte para young vivo */
    if (gc_count_young > 0 && gc_count_old > 0) {
        for (size_t i = 0; i < gc_count_old; i++) {
            void* p = gc_registered_old[i];
            if (!p) continue;
            int saw_y = 0;
            /* Check leve apenas se não for NOSCAN */
            unsigned long long* hdr = HPHL_HDR_PTR(p);
            if (hdr[0] & HPHL_HDR_NOSCAN_BIT) continue;
            size_t sz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
            int is_large = (sz >= GC_LARGE_CARD_OBJ_THRESH);
            unsigned long long* fields = (unsigned long long*)p;
            size_t slots = sz / 8;
            int cid = hphl_hdr_class_id(hdr);
            ClassDescEntry* cd = (cid > 0) ? get_class_desc(cid) : NULL;
            if (cd && cd->bitmap) {
                int nb = cd->nbytes;
                for (size_t s = 0; s < slots; s++) {
                    int by = (int)(s / 8);
                    if (by < nb && !(cd->bitmap[by] & (1u << (s % 8)))) continue;
                    void* c = (void*)(uintptr_t)fields[s];
                    if (c && hasGCHdr(c) && ((HPHL_HDR_WORD(c) & HPHL_HDR_GEN_BIT) == 0)) {
                        if (is_large) {
                            gc_lc_mark_card_locked(p, s / GC_LARGE_CARD_SLOTS, 0);
                        } else {
                            saw_y = 1; break;
                        }
                    }
                }
            } else {
                for (size_t s = 0; s < slots; s++) {
                    void* c = (void*)(uintptr_t)fields[s];
                    if (c && hasGCHdr(c) && ((HPHL_HDR_WORD(c) & HPHL_HDR_GEN_BIT) == 0)) {
                        if (is_large) {
                            gc_lc_mark_card_locked(p, s / GC_LARGE_CARD_SLOTS, 0);
                        } else {
                            saw_y = 1; break;
                        }
                    }
                }
            }
            if (saw_y) hphl_gc_rem_add(p);
        }
    }

    gc_collections++;
    gc_major_count++;
    gc_total_freed += freed;
    gc_last_freed = freed;
    gc_inc_old_count_at_last_finish = gc_count_old;
    gc_inc_promoted_since_major = 0;
    long long dt = hphl_gc_now_ns() - t0;
    if (dt > 0) gc_major_time_ns += dt;
    if (dt > gc_max_pause_ns) gc_max_pause_ns = dt;

    hphl_gc_stw_end();

    if (dt > 10 * 1000 * 1000LL || dotrace) {
        if (dotrace) {
            fprintf(stderr, "[gc] major end freed=%lld young=%zu old=%zu dt_ms=%lld\n",
                    freed, gc_count_young, gc_count_old, dt / 1000000);
        }
        gc_log_optional("major", dt / 1000000, freed, gc_count_young, gc_count_old, 0, 0, 0, 0, 0, 0);
    }
    hphl_gc_unlock();
    return freed;
}

long long hphl_gc_major(void) {
    return hphl_gc_sweep();
}

static int gc_pressure_env = -1;
static int gc_pressure_check(void) {
    if (gc_pressure_env < 0) gc_pressure_env = getenv("HPHL_GC_PRESSURE") ? 1 : 0;
    return gc_pressure_env;
}

void hphl_gc_pressure(void) {
    long long freed = hphl_gc_major();
    if (getenv("HPHL_GC_DEBUG")) {
        fprintf(stderr, "[gc_pressure] major freed=%lld young=%zu old=%zu\n",
                freed, gc_count_young, gc_count_old);
    }
    gc_minor_count_since_major = 0;
}

void hphl_gc(void) {
    if (gc_pressure_check()) {
        hphl_gc_pressure();
        return;
    }
    gc_minor_count_since_major++;
    if (gc_minor_count_since_major >= GC_MINOR_THRESHOLD) {
        hphl_gc_major();
        gc_minor_count_since_major = 0;
    } else {
        hphl_gc_minor();
    }
}

void hphl_gc_disable(void) {
    hphl_gc_lock();
    gc_disable_depth++;
    hphl_gc_unlock();
}

void hphl_gc_enable(void) {
    hphl_gc_lock();
    if (gc_disable_depth > 0) gc_disable_depth--;
    hphl_gc_unlock();
}

void hphl_gc_collect(void) {
    hphl_gc_pressure();
}

/* Snapshot completo de telemetria GC em 18 i64 (144 bytes) — zero alocacao, lock-free */
void hphl_gc_stats_snapshot(void* out_ptr) {
    if (!out_ptr) return;
    long long* out = (long long*)out_ptr;
    out[0]  = __atomic_load_n(&gc_minor_count, __ATOMIC_RELAXED);
    out[1]  = __atomic_load_n(&gc_major_count, __ATOMIC_RELAXED);
    out[2]  = __atomic_load_n(&gc_inc_major_count, __ATOMIC_RELAXED);
    out[3]  = __atomic_load_n(&gc_emerg_count, __ATOMIC_RELAXED);
    out[4]  = __atomic_load_n(&gc_minor_time_ns, __ATOMIC_RELAXED);
    out[5]  = __atomic_load_n(&gc_major_time_ns, __ATOMIC_RELAXED);
    out[6]  = __atomic_load_n(&gc_inc_step_time_ns, __ATOMIC_RELAXED);
    out[7]  = __atomic_load_n(&gc_stw_time_ns, __ATOMIC_RELAXED);
    out[8]  = __atomic_load_n(&gc_total_freed, __ATOMIC_RELAXED);
    out[9]  = (long long)__atomic_load_n(&gc_count_young, __ATOMIC_RELAXED);
    out[10] = (long long)__atomic_load_n(&gc_count_old, __ATOMIC_RELAXED);
    out[11] = (long long)__atomic_load_n(&gc_pending_dead_old_bytes, __ATOMIC_RELAXED);
    out[12] = (long long)__atomic_load_n(&gc_rem_count, __ATOMIC_RELAXED);
    out[13] = (long long)__atomic_load_n(&gc_lc_count, __ATOMIC_RELAXED);
    out[14] = (long long)__atomic_load_n(&gc_inc_state, __ATOMIC_RELAXED);
    out[15] = __atomic_load_n(&gc_total_alloc_bytes, __ATOMIC_RELAXED);
    out[16] = __atomic_load_n(&gc_total_alloc_objs, __ATOMIC_RELAXED);
    out[17] = __atomic_load_n(&gc_max_pause_ns, __ATOMIC_RELAXED);
}

/* =========================================================================
 * 17. hphl_fast_zero e Alocadores Públicos (shared / pod / array / str / sso)
 * ========================================================================= */
static inline void hphl_fast_zero(void* p, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
    if (n == 16) {
        __asm__ volatile (
            "xorq %%rax, %%rax\n\t"
            "movq %%rax, (%0)\n\t"
            "movq %%rax, 8(%0)\n\t"
            : : "r"(p) : "rax", "memory"
        );
        return;
    }
    if (n == 24) {
        __asm__ volatile (
            "xorq %%rax, %%rax\n\t"
            "movq %%rax, (%0)\n\t"
            "movq %%rax, 8(%0)\n\t"
            "movq %%rax, 16(%0)\n\t"
            : : "r"(p) : "rax", "memory"
        );
        return;
    }
    if (n == 32) {
#if defined(__AVX2__)
        __asm__ volatile (
            "vpxor %%ymm0, %%ymm0, %%ymm0\n\t"
            "vmovdqu %%ymm0, (%0)\n\t"
            : : "r"(p) : "ymm0", "memory"
        );
#else
        __asm__ volatile (
            "xorq %%rax, %%rax\n\t"
            "movq %%rax, (%0)\n\t"
            "movq %%rax, 8(%0)\n\t"
            "movq %%rax, 16(%0)\n\t"
            "movq %%rax, 24(%0)\n\t"
            : : "r"(p) : "rax", "memory"
        );
#endif
        return;
    }
    if (n == 48) {
#if defined(__AVX2__)
        __asm__ volatile (
            "vpxor %%ymm0, %%ymm0, %%ymm0\n\t"
            "vmovdqu %%ymm0, (%0)\n\t"
            "xorq %%rax, %%rax\n\t"
            "movq %%rax, 32(%0)\n\t"
            "movq %%rax, 40(%0)\n\t"
            : : "r"(p) : "rax", "ymm0", "memory"
        );
#else
        __asm__ volatile (
            "xorq %%rax, %%rax\n\t"
            "movq %%rax, (%0)\n\t"
            "movq %%rax, 8(%0)\n\t"
            "movq %%rax, 16(%0)\n\t"
            "movq %%rax, 24(%0)\n\t"
            "movq %%rax, 32(%0)\n\t"
            "movq %%rax, 40(%0)\n\t"
            : : "r"(p) : "rax", "memory"
        );
#endif
        return;
    }
    if (n == 64) {
#if defined(__AVX2__)
        __asm__ volatile (
            "vpxor %%ymm0, %%ymm0, %%ymm0\n\t"
            "vmovdqu %%ymm0, (%0)\n\t"
            "vmovdqu %%ymm0, 32(%0)\n\t"
            : : "r"(p) : "ymm0", "memory"
        );
#else
        __asm__ volatile (
            "xorq %%rax, %%rax\n\t"
            "movq %%rax, (%0)\n\t"
            "movq %%rax, 8(%0)\n\t"
            "movq %%rax, 16(%0)\n\t"
            "movq %%rax, 24(%0)\n\t"
            "movq %%rax, 32(%0)\n\t"
            "movq %%rax, 40(%0)\n\t"
            "movq %%rax, 48(%0)\n\t"
            "movq %%rax, 56(%0)\n\t"
            : : "r"(p) : "rax", "memory"
        );
#endif
        return;
    }
    if (n == 128) {
#if defined(__AVX2__)
        __asm__ volatile (
            "vpxor %%ymm0, %%ymm0, %%ymm0\n\t"
            "vmovdqu %%ymm0, (%0)\n\t"
            "vmovdqu %%ymm0, 32(%0)\n\t"
            "vmovdqu %%ymm0, 64(%0)\n\t"
            "vmovdqu %%ymm0, 96(%0)\n\t"
            : : "r"(p) : "ymm0", "memory"
        );
        return;
#endif
    }
#endif
    memset(p, 0, n);
}

extern int hphl_in_scratch(void);
extern void* hphl_llvm_arena_alloc(size_t n);

/* Side-table preguiçosa de refcount — alocada SOMENTE se hphl_shared_retain for chamado! */
typedef struct { void* ptr; long long count; } GcRcEntry;
static GcRcEntry* gc_rc_tbl = NULL;
static size_t gc_rc_cap = 0;
static size_t gc_rc_len = 0;

static void gc_rc_cleanup_locked(void) {
    if (gc_rc_tbl) { free(gc_rc_tbl); gc_rc_tbl = NULL; }
    gc_rc_cap = 0;
    gc_rc_len = 0;
}

static void gc_rc_inc(void* p) {
    hphl_gc_lock();
    if (!gc_rc_tbl || (gc_rc_len + 1) * 10 >= gc_rc_cap * 6) {
        size_t ncap = gc_rc_cap ? gc_rc_cap * 2 : 64;
        GcRcEntry* nt = (GcRcEntry*)calloc(ncap, sizeof(GcRcEntry));
        if (nt) {
            size_t mask = ncap - 1;
            for (size_t i = 0; i < gc_rc_cap; i++) {
                if (!gc_rc_tbl[i].ptr || gc_rc_tbl[i].count <= 0) continue;
                size_t idx = ((uintptr_t)gc_rc_tbl[i].ptr >> 4) & mask;
                while (nt[idx].ptr) idx = (idx + 1) & mask;
                nt[idx] = gc_rc_tbl[i];
            }
            free(gc_rc_tbl);
            gc_rc_tbl = nt;
            gc_rc_cap = ncap;
        }
    }
    if (gc_rc_tbl) {
        size_t mask = gc_rc_cap - 1;
        size_t idx = ((uintptr_t)p >> 4) & mask;
        for (;;) {
            if (gc_rc_tbl[idx].ptr == p) { gc_rc_tbl[idx].count++; break; }
            if (!gc_rc_tbl[idx].ptr) {
                gc_rc_tbl[idx].ptr = p;
                gc_rc_tbl[idx].count = 2; /* implícito 1 + retain 1 */
                gc_rc_len++;
                break;
            }
            idx = (idx + 1) & mask;
        }
        HPHL_HDR_WORD(p) |= HPHL_HDR_RC_BIT;
    }
    hphl_gc_unlock();
}

static int gc_rc_dec_is_zero(void* p) {
    int zero = 1;
    hphl_gc_lock();
    if (gc_rc_tbl && gc_rc_cap > 0) {
        size_t mask = gc_rc_cap - 1;
        size_t idx = ((uintptr_t)p >> 4) & mask;
        for (size_t step = 0; step < gc_rc_cap; step++) {
            if (gc_rc_tbl[idx].ptr == p) {
                if (--gc_rc_tbl[idx].count > 0) {
                    zero = 0;
                } else {
                    gc_rc_tbl[idx].count = 0;
                    HPHL_HDR_WORD(p) &= ~HPHL_HDR_RC_BIT;
                    zero = 1;
                }
                break;
            }
            if (!gc_rc_tbl[idx].ptr) break;
            idx = (idx + 1) & mask;
        }
    }
    hphl_gc_unlock();
    return zero;
}

void* hphl_shared_alloc(size_t n) {
    size_t rec_sz = (n > 0) ? n : 8;
    if (__builtin_expect(hphl_telemetry_scratch_hook && hphl_telemetry_scratch_hook(), 0)) {
        size_t alloc_sz = 8 + ((rec_sz + 7) & ~7);
        unsigned long long* hdr = (unsigned long long*)hphl_scratch_alloc_hook(alloc_sz);
        if (!hdr) { hphl_panic("scratch: sem memoria"); return 0; }
        hdr[0] = (rec_sz & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_SCRATCH_BIT;
        return (void*)(hdr + 1);
    }
    HphlThreadRoots* tr = hphl_get_thread_roots();
    int is_tlab = (rec_sz + 8 <= HPHL_TLAB_MAX_OBJ);
    int zeroed = 0;
    unsigned long long* hdr = (unsigned long long*)hphl_gc_alloc_fast_tr(tr, rec_sz, &zeroed);
    if (!hdr) { hphl_panic("shared: sem memoria"); return 0; }
    void* p = (void*)(hdr + 1);
    if (!zeroed) hphl_fast_zero(p, rec_sz);
    hdr[0] = (rec_sz & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | (is_tlab ? HPHL_HDR_TLAB_BIT : 0);
    hphl_gc_register_tr(tr, p);
    return p;
}

void* hphl_shared_alloc_pod_copy(const void* src, size_t n) {
    size_t rec_sz = (n > 0) ? n : 8;
    if (__builtin_expect(hphl_telemetry_scratch_hook && hphl_telemetry_scratch_hook(), 0)) {
        size_t alloc_sz = 8 + ((rec_sz + 7) & ~7);
        unsigned long long* hdr = (unsigned long long*)hphl_scratch_alloc_hook(alloc_sz);
        if (!hdr) { hphl_panic("scratch: sem memoria"); return 0; }
        void* p = (void*)(hdr + 1);
        if (src && n) memcpy(p, src, n);
        hdr[0] = (rec_sz & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_SCRATCH_BIT | HPHL_HDR_NOSCAN_BIT;
        return p;
    }
    HphlThreadRoots* tr = hphl_get_thread_roots();
    int is_tlab = (rec_sz + 8 <= HPHL_TLAB_MAX_OBJ);
    int zeroed = 0;
    unsigned long long* hdr = (unsigned long long*)hphl_gc_alloc_fast_tr(tr, rec_sz, &zeroed);
    if (!hdr) { hphl_panic("shared: sem memoria"); return 0; }
    void* p = (void*)(hdr + 1);
    if (__builtin_expect(src != NULL && n > 0, 1)) {
        memcpy(p, src, n);
    } else if (!zeroed) {
        hphl_fast_zero(p, rec_sz);
    }
    hdr[0] = (rec_sz & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_NOSCAN_BIT | (is_tlab ? HPHL_HDR_TLAB_BIT : 0);
    hphl_gc_register_tr(tr, p);
    return p;
}

void* hphl_gc_alloc_array(size_t nbytes) {
    if (nbytes == 0) nbytes = 8;
    void* p = hphl_shared_alloc(nbytes);
    if (p) HPHL_HDR_WORD(p) |= HPHL_HDR_SCAN_ALL_BIT;
    return p;
}

void* hphl_shared_alloc_typed(size_t n, int classId) {
    size_t rec_sz = (n > 0) ? n : 8;
    if (__builtin_expect(hphl_telemetry_scratch_hook && hphl_telemetry_scratch_hook(), 0)) {
        size_t alloc_sz = 8 + ((rec_sz + 7) & ~7);
        unsigned long long* hdr = (unsigned long long*)hphl_scratch_alloc_hook(alloc_sz);
        if (!hdr) { hphl_panic("scratch: sem memoria"); return 0; }
        hdr[0] = (rec_sz & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_SCRATCH_BIT |
                 (((unsigned long long)classId << HPHL_HDR_CLSID_SHIFT) & HPHL_HDR_CLSID_MASK);
        return (void*)(hdr + 1);
    }
    HphlThreadRoots* tr = hphl_get_thread_roots();
    int is_tlab = (rec_sz + 8 <= HPHL_TLAB_MAX_OBJ);
    int zeroed = 0;
    unsigned long long* hdr = (unsigned long long*)hphl_gc_alloc_fast_tr(tr, rec_sz, &zeroed);
    if (!hdr) { hphl_panic("shared: sem memoria"); return 0; }
    void* p = (void*)(hdr + 1);
    if (!zeroed) hphl_fast_zero(p, rec_sz);
    hdr[0] = (rec_sz & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | (is_tlab ? HPHL_HDR_TLAB_BIT : 0) |
             (((unsigned long long)classId << HPHL_HDR_CLSID_SHIFT) & HPHL_HDR_CLSID_MASK);
    hphl_gc_register_tr(tr, p);
    return p;
}

void* hphl_shared_retain(void* p) {
    if (p && hasGCHdr(p)) gc_rc_inc(p);
    return p;
}

long long hphl_shared_release(void* p) {
    if (!p) return 0;
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    unsigned long long w = hdr[0];
    if (w & (HPHL_HDR_SCRATCH_BIT | HPHL_HDR_DEAD_BIT)) return 1;
    if (__builtin_expect((w & HPHL_HDR_RC_BIT) != 0, 0)) {
        if (!gc_rc_dec_is_zero(p)) return 0;
    }
    size_t sz = (size_t)(w & HPHL_HDR_SIZE_MASK);
    if (hphl_gc_unregister_fast(p)) {
        hphl_tc_free(p, sz);
    }
    return 1;
}

void* hphl_str_alloc(size_t n) {
    void* p = hphl_shared_alloc(n);
    if (!p) { hphl_panic("str: sem memoria"); return 0; }
    HPHL_HDR_WORD(p) |= HPHL_HDR_NOSCAN_BIT;
    return p;
}

void* hphl_str_alloc_exact(size_t len) {
    if (len >= 0x3FFFFFFFULL) { hphl_panic("str: tamanho excede limite"); return 0; }
    void* p = hphl_shared_alloc(len + 1);
    if (!p) { hphl_panic("str: sem memoria"); return 0; }
    HPHL_HDR_WORD(p) |= (HPHL_HDR_NOSCAN_BIT | HPHL_HDR_EXACT_STR_BIT);
    ((char*)p)[len] = '\0';
    return p;
}

int64_t hphl_str_exact_len(const char* s) {
    if (!s || !hasGCHdr((void*)s)) return -1;
    unsigned long long hdr = HPHL_HDR_WORD(s);
    if (!(hdr & HPHL_HDR_EXACT_STR_BIT)) return -1;
    size_t sz = (size_t)(hdr & HPHL_HDR_SIZE_MASK);
    if (sz == 0 || s[sz - 1] != '\0') return -1;
    return (int64_t)(sz - 1);
}

void* hphl_sso_alloc(size_t n) {
    if (n == 0 || n > 24) return NULL;
    return hphl_str_alloc_exact(n - 1);
}

int hphl_gc_is_managed(void* p) {
    if (!p || !hasGCHdr(p)) return 0;
    if (HPHL_HDR_WORD(p) & HPHL_HDR_SCRATCH_BIT) return 0;
    return 1;
}

void hphl_gc_free_managed(void* p) {
    if (!p) return;
    unsigned long long* hdr = HPHL_HDR_PTR(p);
    if (hdr[0] & (HPHL_HDR_SCRATCH_BIT | HPHL_HDR_DEAD_BIT)) return;
    size_t sz = (size_t)(hdr[0] & HPHL_HDR_SIZE_MASK);
    if (hphl_gc_unregister_fast(p)) {
        hphl_tc_free(p, sz);
    }
}
