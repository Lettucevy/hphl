/* ---------------------------------------------------------------------------
 * M10.2 (v0.47): alocadores especializados das Memory Policies (spec ï¿½3)
 *
 * arena  ï¿½ bump allocator por frame de funï¿½ï¿½o: blocos encadeados; tudo ï¿½
 *          liberado de uma vez com hphl_arena_free_all(handle) no retorno.
 * pool   ï¿½ freelist por classe de tamanho (thread-local, sem locks):
 *          reuso O(1) para objetos reciclados (partï¿½culas, projï¿½teis).
 * shared ï¿½ refcount atï¿½mico: liberado quando chega a zero.
 * --------------------------------------------------------------------------- */

#ifndef HPHL_ARENA_BLOCK_DEFINED
#define HPHL_ARENA_BLOCK_DEFINED
typedef struct HphlArenaBlock {
    struct HphlArenaBlock* next;
    size_t used;
    size_t cap;
    size_t pad; /* garante alinhamento de 16 bytes para payloads subsequentes */
} HphlArenaBlock;
#endif

void* hphl_arena_alloc(void** arena, size_t n) {
    HphlArenaBlock* b = (HphlArenaBlock*)*arena;
    if (!b || b->used + n > b->cap) {
        size_t cap = n > 4096 ? n : 4096;
        b = (HphlArenaBlock*)malloc(sizeof(HphlArenaBlock) + cap);
        if (!b) { hphl_panic("arena: sem memoria"); return 0; }
        b->used = 0;
        b->cap = cap;
        b->next = (HphlArenaBlock*)*arena;
        *arena = b;
    }
    void* p = (char*)(b + 1) + b->used;
    b->used += n; /* M_RV1 F1: sem padding - evita garbage entre objetos */
    memset(p, 0, n); /* objetos nascem zerados */
    return p;
}

void hphl_arena_free_all(void* arena) {
    while (arena) {
        HphlArenaBlock* b = (HphlArenaBlock*)arena;
        arena = b->next;
        free(b);
    }
}

/* M11.9: reset da frame-arena â€” devolve TODOS os blocos de uma vez sem
 * desmapear nada (o handle zera; o prximo alloc recomea do zero). Os
 * ponteiros emitidos antes do reset ficam invlidos: o compilador rejeita
 * acessos posteriores (USE AFTER FREE, semantic.cpp). */
void hphl_arena_reset(void** arena) {
    if (!arena) return; /* backend sem frame-arena (LLVM): no-op */
    hphl_arena_free_all(*arena);
    *arena = 0;
}
/* pool: bins por classe (8 << cls).
 * Fase 2.2: Alocador pool Lock-Free com Revistas por Thread (Magazine Allocator).
 * Cada thread mantém um cache privado de 16 nós livres por classe de tamanho.
 * Acesso local é O(1) e 100% livre de locks ou contenção atômica.
 * Quando a revista esvazia ou enche, transfere um lote de nós para/de o bin global sob spinlock.
 */
typedef struct HphlPoolNode { struct HphlPoolNode* next; } HphlPoolNode;
#define HPHL_POOL_CLASSES 13 /* até 32 KiB */
#define HPHL_POOL_MAG_CAP 16 /* nós privados por classe de tamanho por thread */

typedef struct HphlThreadMagazine {
    HphlPoolNode* nodes[HPHL_POOL_CLASSES][HPHL_POOL_MAG_CAP];
    int count[HPHL_POOL_CLASSES];
} HphlThreadMagazine;

static HPHL_THREAD_LOCAL HphlThreadMagazine hphl_pool_mag;

static HphlPoolNode* hphl_pool_bins[HPHL_POOL_CLASSES];
static volatile int hphl_pool_lock = 0;

static inline int hphl_pool_class(size_t n) {
    int cls = 0;
    size_t sz = 8;
    while (sz < n && cls < HPHL_POOL_CLASSES - 1) { sz <<= 1; cls++; }
    return cls;
}

void* hphl_pool_alloc(size_t n) {
    if (n > ((size_t)8 << (HPHL_POOL_CLASSES - 1))) return malloc(n);
    int cls = hphl_pool_class(n);

    /* 1. Fast path lock-free: consome nó da revista privada da thread */
    if (hphl_pool_mag.count[cls] > 0) {
        HphlPoolNode* nd = hphl_pool_mag.nodes[cls][--hphl_pool_mag.count[cls]];
        memset((void*)nd, 0, n);
        return (void*)nd;
    }

    /* 2. Slow path: revista local vazia — transfere lote do bin global */
    while (__sync_lock_test_and_set(&hphl_pool_lock, 1)) { /* spin */ }
    HphlPoolNode* head = hphl_pool_bins[cls];
    if (head) {
        int to_take = HPHL_POOL_MAG_CAP / 2;
        int taken = 0;
        HphlPoolNode* cur = head;
        while (cur && taken < to_take) {
            hphl_pool_mag.nodes[cls][taken++] = cur;
            cur = cur->next;
        }
        hphl_pool_bins[cls] = cur;
        hphl_pool_mag.count[cls] = taken;
    }
    __sync_lock_release(&hphl_pool_lock);

    if (hphl_pool_mag.count[cls] > 0) {
        HphlPoolNode* nd = hphl_pool_mag.nodes[cls][--hphl_pool_mag.count[cls]];
        memset((void*)nd, 0, n);
        return (void*)nd;
    }

    /* 3. Global também vazio: aloca bloco novo do sistema */
    void* fresh = malloc((size_t)8 << cls);
    if (fresh) memset(fresh, 0, n);
    return fresh;
}

void hphl_pool_free(void* p, size_t n) {
    if (!p) return;
    if (n > ((size_t)8 << (HPHL_POOL_CLASSES - 1))) { free(p); return; }
    int cls = hphl_pool_class(n);

    /* 1. Fast path lock-free: devolve para a revista privada se houver espaço */
    if (hphl_pool_mag.count[cls] < HPHL_POOL_MAG_CAP) {
        hphl_pool_mag.nodes[cls][hphl_pool_mag.count[cls]++] = (HphlPoolNode*)p;
        return;
    }

    /* 2. Slow path: revista cheia — transfere metade para o bin global */
    int to_flush = HPHL_POOL_MAG_CAP / 2;
    while (__sync_lock_test_and_set(&hphl_pool_lock, 1)) { /* spin */ }
    for (int i = 0; i < to_flush; i++) {
        HphlPoolNode* nd = hphl_pool_mag.nodes[cls][--hphl_pool_mag.count[cls]];
        nd->next = hphl_pool_bins[cls];
        hphl_pool_bins[cls] = nd;
    }
    __sync_lock_release(&hphl_pool_lock);

    /* Agora há espaço na revista privada */
    hphl_pool_mag.nodes[cls][hphl_pool_mag.count[cls]++] = (HphlPoolNode*)p;
}

/* Fase 2.3: Frame-Arena Thread-Local para o Backend LLVM.
 * Buffer contíguo de 16 MiB por thread para alocações bump em O(1).
 * O ponteiro corrente é restaurado no epílogo das funções pelo IR emitido.
 */
#define HPHL_LLVM_ARENA_SIZE (16 * 1024 * 1024)
static HPHL_THREAD_LOCAL char* hphl_llvm_arena_buffer = NULL;
HPHL_THREAD_LOCAL char* hphl_llvm_arena_ptr = NULL;
HPHL_THREAD_LOCAL char* hphl_llvm_arena_limit = NULL;

static void hphl_llvm_arena_ensure(void) {
    if (!hphl_llvm_arena_buffer) {
        hphl_llvm_arena_buffer = (char*)malloc(HPHL_LLVM_ARENA_SIZE);
        if (!hphl_llvm_arena_buffer) {
            hphl_panic("llvm_arena: sem memoria");
            return;
        }
    }
    hphl_llvm_arena_ptr = hphl_llvm_arena_buffer;
    hphl_llvm_arena_limit = hphl_llvm_arena_buffer + HPHL_LLVM_ARENA_SIZE;
}

void* hphl_llvm_arena_save(void) {
    if (__builtin_expect(!hphl_llvm_arena_ptr, 0)) {
        hphl_llvm_arena_ensure();
    }
    return (void*)hphl_llvm_arena_ptr;
}

void* hphl_llvm_arena_alloc(size_t n) {
    if (__builtin_expect(!hphl_llvm_arena_ptr, 0)) {
        hphl_llvm_arena_ensure();
    }
    size_t aligned = (n + 15) & ~15;
    if (hphl_llvm_arena_ptr + aligned <= hphl_llvm_arena_limit) {
        char* p = hphl_llvm_arena_ptr;
        hphl_llvm_arena_ptr += aligned;
        memset(p, 0, n);
        return p;
    }
    /* Fallback caso a arena de 16 MiB esgote em recursão excessiva */
    return calloc(1, n);
}

void hphl_llvm_arena_reset(void* save_ptr) {
    if (hphl_llvm_arena_buffer &&
        save_ptr >= (void*)hphl_llvm_arena_buffer &&
        save_ptr <= (void*)hphl_llvm_arena_limit) {
        hphl_llvm_arena_ptr = (char*)save_ptr;
    }
}

/* Fase 6.4: Bloco de Scratchpad Escopado (scratch { ... }).
 * Utiliza o buffer TLS da arena contígua de 16 MiB por thread.
 * Salva e restaura o bump pointer em O(1), e rastreia profundidade de escopo scratch.
 */
static HPHL_THREAD_LOCAL int hphl_scratch_depth = 0;

int hphl_in_scratch(void) {
    return hphl_scratch_depth > 0;
}

void* hphl_scratch_mark(void) {
    hphl_telemetry_scratch_hook = hphl_in_scratch;
    hphl_scratch_alloc_hook = hphl_llvm_arena_alloc;
    hphl_scratch_depth++;
    return hphl_llvm_arena_save();
}

void hphl_scratch_reset(void* old_ptr) {
    if (hphl_scratch_depth > 0) hphl_scratch_depth--;
    hphl_llvm_arena_reset(old_ptr);
}

void* hphl_scratch_alloc(size_t n) {
    return hphl_llvm_arena_alloc(n);
}

int hphl_is_scratch_ptr(void* p) {
    if (!p || !hphl_llvm_arena_buffer) return 0;
    if (p >= (void*)hphl_llvm_arena_buffer && p < (void*)hphl_llvm_arena_limit) {
        return 1;
    }
    return 0;
}

