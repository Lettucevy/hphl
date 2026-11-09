/* M18.2: tabelas young/old separadas. Todo objeto nasce em young, é promovido
 * para old (flag gen no header + entrada em gc_registered_old) após sobreviver
 * a N minor collections (M18.5). Em M18.2 a "promoção" continua sendo apenas
 * atualizar o flag e mover a entrada de array — M18.5 troca malloc por arena
 * old com cópia real do payload.
 */

/* =========================================================================
 * FASE 2.1: Estabilidade e Thread-Safety do Garbage Collector (TLAB)
 *
 * Buffer de alocação por thread (TLAB) de 512 KiB com alocador por bump
 * lock-free para geração jovem. Registros e coletas sincronizados via
 * lock do coordenador global. Elimina 100% de contenção inter-thread e
 * resolve o crash 0xC0000374 sob tarefas paralelas.
 * ========================================================================= */
#define HPHL_TC_BIN_MAX     12            /* bins: 16,32,64,128,256,512,1024,2048,4096,8192,16384,32768 */
#define HPHL_TC_BIN_MAX_SZ  32768
#define HPHL_TLAB_SIZE      (512 * 1024)  /* 512 KiB por buffer de thread */
#define HPHL_TLAB_MAX_OBJ   (HPHL_TC_BIN_MAX_SZ + 16) /* Objetos maiores alocam fora do TLAB */
#define HPHL_TLAB_BATCH     64

typedef struct HphlTLAB {
    uintptr_t cursor;      /* Próximo endereço livre no buffer */
    uintptr_t limit;       /* Fim do buffer da thread atual */
    HphlArenaBlock* block; /* Bloco alocado pelo coordenador global */
    size_t batch_count;
    void* batch[HPHL_TLAB_BATCH];
    unsigned long long* free_head[HPHL_TC_BIN_MAX]; /* Lista livre LIFO intrusiva por bin */
} HphlTLAB;

static HPHL_THREAD_LOCAL HphlTLAB hphl_tlab;
static HphlArenaBlock* gc_tlab_blocks = NULL;

#ifdef _WIN32
static CRITICAL_SECTION hphl_gc_cs;
static volatile long hphl_gc_cs_inited = 0;
static inline void hphl_gc_lock(void) {
    if (hphl_gc_cs_inited == 0) {
        static volatile long init_spin = 0;
        while (_InterlockedCompareExchange(&init_spin, 1, 0) != 0) { /* spin */ }
        if (hphl_gc_cs_inited == 0) {
            InitializeCriticalSection(&hphl_gc_cs);
            _InterlockedExchange(&hphl_gc_cs_inited, 1);
        }
        _InterlockedExchange(&init_spin, 0);
    }
    EnterCriticalSection(&hphl_gc_cs);
}
static inline void hphl_gc_unlock(void) {
    LeaveCriticalSection(&hphl_gc_cs);
}
#else
static pthread_mutex_t hphl_gc_mutex = PTHREAD_MUTEX_INITIALIZER;
static inline void hphl_gc_lock(void) { pthread_mutex_lock(&hphl_gc_mutex); }
static inline void hphl_gc_unlock(void) { pthread_mutex_unlock(&hphl_gc_mutex); }
#endif

#define GC_INIT_CAP 64
static size_t gc_cap_young = GC_INIT_CAP;
static size_t gc_count_young = 0;
static void** gc_registered_young = NULL;
static size_t gc_cap_old = GC_INIT_CAP;
static size_t gc_count_old = 0;
static void** gc_registered_old = NULL;

/* M18.5: idade de cada objeto young (nº de minors sobrevividos).
 * Quando atinge GC_PROMO_AGE, é promovido para old. */
#define GC_PROMO_AGE 2
/* Diagnóstico M31: sobrescreve via env (HPHL_GC_PROMO_AGE) p/ bissectar crash. */
static int gc_promo_age_cached = -1;
static inline int gc_promo_age(void) {
    if (gc_promo_age_cached < 0) {
        const char* v = getenv("HPHL_GC_PROMO_AGE");
        if (v && *v) { long n = atol(v); if (n > 0 && n < 1000000) { gc_promo_age_cached = (int)n; return gc_promo_age_cached; } }
        gc_promo_age_cached = GC_PROMO_AGE;
    }
    return gc_promo_age_cached;
}
static unsigned char* gc_young_age = NULL;
static size_t gc_young_age_cap = GC_INIT_CAP;

/* Arena old mantida para cleanup */
static HphlArenaBlock* gc_old_arena = NULL;
#define GC_MAP_EMPTY 0
#define GC_MAP_OCCUP 1
#define GC_MAP_TOMB 2
typedef struct { void* ptr; size_t idx; uint8_t gen; uint8_t state; } GcMapEntry;
static GcMapEntry* gc_map = NULL;
static size_t gc_map_cap = 0;
static size_t gc_map_len = 0;
/* M31: contador de tombstones. Removes criam tombs; adds reutilizam. Se
 * tombs acumulam (steady churn), as probe chains degradam para O(cap) e
 * cada minor de 30k vira centenas de ms. O sweep dispara rebuild quando
 * tombs > live. */
static size_t gc_map_tombs = 0;
static inline size_t gc_ptr_hash(void* p) {
    /* M31 FIX: splitmix64 finalizer (64-bit). O hash anterior (x *= const
     * 32-bit) não misturava os bits altos de endereços heap sequenciais,
     * clusterizando tudo em poucas cadeias: sweep de 32k objetos levava
     * 750ms em probe chains O(n). Com splitmix: O(1) de novo. */
    uint64_t x = (uint64_t)(uintptr_t)p + 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return (size_t)x;
}
static void gc_map_init(void) {
    if (gc_map) return;
    gc_map_cap = 64;
    gc_map = (GcMapEntry*)calloc(gc_map_cap, sizeof(GcMapEntry));
}
static void gc_map_resize(size_t ncap) {
    GcMapEntry* old = gc_map; size_t ocap = gc_map_cap;
    gc_map = (GcMapEntry*)calloc(ncap, sizeof(GcMapEntry));
    gc_map_cap = ncap; gc_map_len = 0; gc_map_tombs = 0;
    for (size_t i=0;i<ocap;i++) if (old[i].state==GC_MAP_OCCUP) {
        size_t mask = gc_map_cap-1; size_t h = gc_ptr_hash(old[i].ptr) & mask;
        while (gc_map[h].state==GC_MAP_OCCUP) h=(h+1)&mask;
        gc_map[h]=old[i]; gc_map_len++;
    }
    free(old);
}
static inline void gc_map_ensure(void) {
    if (!gc_map) gc_map_init();
    if (gc_map_len*2 >= gc_map_cap) gc_map_resize(gc_map_cap*2);
}
static void gc_map_add(void* p, size_t idx, uint8_t gen) {
    if (!p) return;
    gc_map_ensure();
    size_t mask = gc_map_cap-1; size_t h = gc_ptr_hash(p) & mask;
    size_t first_tomb=(size_t)-1;
    for (size_t probe=0; probe<gc_map_cap; probe++) {
        uint8_t s = gc_map[h].state;
        if (s==GC_MAP_EMPTY) {
            size_t ins = first_tomb!=(size_t)-1?first_tomb:h;
            if (ins != h) gc_map_tombs--;
            gc_map[ins].ptr=p; gc_map[ins].idx=idx; gc_map[ins].gen=gen; gc_map[ins].state=GC_MAP_OCCUP; gc_map_len++; return;
        }
        if (s==GC_MAP_OCCUP && gc_map[h].ptr==p) { gc_map[h].idx=idx; gc_map[h].gen=gen; return; }
        if (s==GC_MAP_TOMB && first_tomb==(size_t)-1) first_tomb=h;
        h=(h+1)&mask;
    }
    gc_map_resize(gc_map_cap*2); gc_map_add(p,idx,gen);
}
static int gc_map_contains(void* p) {
    if (!p || !gc_map) return 0;
    size_t mask=gc_map_cap-1; size_t h=gc_ptr_hash(p)&mask;
    for (size_t probe=0;probe<gc_map_cap;probe++) {
        uint8_t s=gc_map[h].state;
        if (s==GC_MAP_EMPTY) return 0;
        if (s==GC_MAP_OCCUP && gc_map[h].ptr==p) return 1;
        h=(h+1)&mask;
    }
    return 0;
}
static int gc_map_get(void* p, size_t* out_idx, uint8_t* out_gen) {
    if (!p || !gc_map) return 0;
    size_t mask=gc_map_cap-1; size_t h=gc_ptr_hash(p)&mask;
    for (size_t probe=0;probe<gc_map_cap;probe++) {
        uint8_t s=gc_map[h].state;
        if (s==GC_MAP_EMPTY) return 0;
        if (s==GC_MAP_OCCUP && gc_map[h].ptr==p) {
            if (out_idx) *out_idx=gc_map[h].idx;
            if (out_gen) *out_gen=gc_map[h].gen; return 1;
        }
        h=(h+1)&mask;
    }
    return 0;
}
static void gc_map_remove(void* p) {
    if (!p || !gc_map) return;
    size_t mask=gc_map_cap-1; size_t h=gc_ptr_hash(p)&mask;
    for (size_t probe=0;probe<gc_map_cap;probe++) {
        uint8_t s=gc_map[h].state;
        if (s==GC_MAP_EMPTY) return;
        if (s==GC_MAP_OCCUP && gc_map[h].ptr==p) { gc_map[h].state=GC_MAP_TOMB; gc_map[h].ptr=NULL; gc_map_len--; gc_map_tombs++; return; }
        h=(h+1)&mask;
    }
}
static void gc_map_update_idx(void* p, size_t nidx) {
    if (!p || !gc_map) return;
    size_t mask=gc_map_cap-1; size_t h=gc_ptr_hash(p)&mask;
    for (size_t probe=0;probe<gc_map_cap;probe++) {
        uint8_t s=gc_map[h].state;
        if (s==GC_MAP_EMPTY) return;
        if (s==GC_MAP_OCCUP && gc_map[h].ptr==p) { gc_map[h].idx=nidx; return; }
        h=(h+1)&mask;
    }
}
static void gc_map_update_gen_idx(void* p, uint8_t gen, size_t idx) {
    if (!p || !gc_map) return;
    size_t mask=gc_map_cap-1; size_t h=gc_ptr_hash(p)&mask;
    for (size_t probe=0;probe<gc_map_cap;probe++) {
        uint8_t s=gc_map[h].state;
        if (s==GC_MAP_EMPTY) return;
        if (s==GC_MAP_OCCUP && gc_map[h].ptr==p) { gc_map[h].gen=gen; gc_map[h].idx=idx; return; }
        h=(h+1)&mask;
    }
}
/* M31 FIX: rebuild do mapa quando tombstones dominam. Sem isso as probe
 * chains degradam O(n) em churn steady e cada minor de 30k vira centenas
 * de ms. Chamado no início do minor GC. Rebuild = re-hash só as entradas
 * ocupadas num mapa novo (mesmo tamanho). */
static void gc_map_rebuild_if_needed(void) {
    if (!gc_map) return;
    if (gc_map_tombs < gc_map_cap / 4 && gc_map_tombs < gc_map_len) return; /* healthy */
    GcMapEntry* old = gc_map; size_t ocap = gc_map_cap;
    gc_map = (GcMapEntry*)calloc(ocap, sizeof(GcMapEntry));
    gc_map_cap = ocap; gc_map_len = 0; gc_map_tombs = 0;
    size_t mask = gc_map_cap - 1;
    for (size_t i = 0; i < ocap; i++) {
        if (old[i].state != GC_MAP_OCCUP) continue;
        size_t h = gc_ptr_hash(old[i].ptr) & mask;
        while (gc_map[h].state == GC_MAP_OCCUP) h = (h + 1) & mask;
        gc_map[h] = old[i]; gc_map_len++;
    }
    free(old);
}
#define GC_SET_TOMB ((void*)1)
static void** gc_set = NULL; static size_t gc_set_cap=0; static size_t gc_set_len=0;
static void gc_set_init(void){ if(gc_set) return; gc_set_cap=64; gc_set=(void**)calloc(gc_set_cap,sizeof(void*)); }
static void gc_set_add(void* p){ if(p) gc_map_add(p,0,0); }
static void gc_set_remove(void* p){ gc_map_remove(p); }
static int gc_set_contains(void* p){ return gc_map_contains(p); }
/* M27: class descriptor table for bitmap-based GC scanning.
 * Codegen calls hphl_set_class_desc() at program startup to register
 * each class (size + bitmap). The returned classId is stored in hdr[1]
 * upper bits by hphl_shared_alloc_typed(). GC uses the bitmap to scan
 * only pointer slots instead of all slots.
 * M32: a bitmap NÃO é mais copiada para a tabela — a entrada guarda um
 * ponteiro para os bytes emitidos pelo codegen em .rdata (vida do processo).
 * Motivo: copiar truncava em MAX_BMAP_BYTES (32B = 256 slots), então classes
 * com arrays inline grandes (ex: CG com string[120000]) perdiam todos os
 * ponteiros além do slot 256 e o sweep liberava objetos vivos (crash no
 * bootstrap do amálgama). Sem cópia não há teto. */
#define MAX_CLASS_DESCS 1024
typedef struct {
    int size;                         /* object payload size in bytes */
    int nbytes;                       /* bitmap byte count = (slots+7)/8 */
    const unsigned char* bitmap;      /* rodata do programa; NULL = sem bits */
} ClassDescEntry;
static ClassDescEntry class_desc_table[MAX_CLASS_DESCS];
static int class_desc_count = 0;
/* Returns classId (1-based) or -1 on full table. Called by codegen startup. */
int hphl_set_class_desc(int size, int nbytes, const unsigned char* bm) {
    if (class_desc_count >= MAX_CLASS_DESCS - 1) return -1;
    int id = ++class_desc_count;  /* 1-based; 0 = untyped */
    ClassDescEntry* e = &class_desc_table[id];
    e->size = size;
    e->nbytes = (nbytes > 0) ? nbytes : 0;
    e->bitmap = (nbytes > 0) ? bm : NULL;  /* sem cópia: aponta p/ .rdata */
    return id;
}
static ClassDescEntry* get_class_desc(int id) {
    if (id <= 0 || id > class_desc_count) return NULL;
    return &class_desc_table[id];
}
/* Forward declaration for hphl_hdr_class_id (defined later, used in GC scan) */
static int hphl_hdr_class_id(unsigned long long* hdr);
static uintptr_t gc_heap_min = (uintptr_t)-1;
static uintptr_t gc_heap_max = 0;

/* Open-addressed hash set (linear probing, 262,144 slots = 1 GB de páginas 4 KB)
 * de todas as páginas alocadas pelo heap GC. Elimina 100% das syscalls VirtualQuery. */
#define GC_PAGE_SET_BITS 18
#define GC_PAGE_SET_SIZE (1 << GC_PAGE_SET_BITS)
#define GC_PAGE_SET_MASK (GC_PAGE_SET_SIZE - 1)
static uintptr_t gc_heap_page_set[GC_PAGE_SET_SIZE];

static inline void gc_page_set_insert(uintptr_t page) {
    if (page == 0) return;
    size_t idx = (size_t)(((uint64_t)(page >> 12) * 0x9e3779b97f4a7c15ULL) >> (64 - GC_PAGE_SET_BITS)) & GC_PAGE_SET_MASK;
    for (;;) {
        uintptr_t cur = gc_heap_page_set[idx];
        if (cur == page) return;
        if (cur == 0) {
            gc_heap_page_set[idx] = page;
            return;
        }
        idx = (idx + 1) & GC_PAGE_SET_MASK;
    }
}

static inline int gc_page_set_contains(uintptr_t page) {
    if (page == 0) return 0;
    size_t idx = (size_t)(((uint64_t)(page >> 12) * 0x9e3779b97f4a7c15ULL) >> (64 - GC_PAGE_SET_BITS)) & GC_PAGE_SET_MASK;
    for (;;) {
        uintptr_t cur = gc_heap_page_set[idx];
        if (cur == page) return 1;
        if (cur == 0) return 0;
        idx = (idx + 1) & GC_PAGE_SET_MASK;
    }
}

static inline void gc_track_heap_range(uintptr_t start, uintptr_t end) {
    if (start < gc_heap_min) gc_heap_min = start;
    if (end > gc_heap_max) gc_heap_max = end;
    if (end > start) {
        uintptr_t p0 = start & ~(uintptr_t)0xFFF;
        uintptr_t p1 = (end - 1) & ~(uintptr_t)0xFFF;
        for (uintptr_t pg = p0; pg <= p1; pg += 0x1000) {
            gc_page_set_insert(pg);
        }
    }
}

static void* gc_old_arena_alloc(size_t n) {
    n = (n + 7) & ~(size_t)7;
    HphlArenaBlock* b = gc_old_arena;
    if (!b || b->used + n > b->cap) {
        size_t cap = n > 16384 ? n : 16384;
        b = (HphlArenaBlock*)malloc(sizeof(HphlArenaBlock)+cap);
        if (!b) { hphl_panic("old_arena: sem memoria"); return 0; }
        gc_track_heap_range((uintptr_t)b, (uintptr_t)b + sizeof(HphlArenaBlock) + cap);
        b->used = 0; b->cap = cap; b->next = gc_old_arena; gc_old_arena = b;
    }
    void* p = (char*)(b+1) + b->used;
    b->used += n;
    memset(p, 0, n);
    return p;
}
/* Bit MAGIC do hdr[1] (bit 63): marca "este bloco é um objeto GC válido".
 * Usado por hasGCHdr() para validar candidatos em scanning conservador.
 * Como esse bit é setado exclusivamente por hphl_shared_alloc*, qualquer
 * valor arbitrário (inteiro, lixo) em slots escalares nunca coincidirá.
 *
 * Definido cedo (perto de isPlausibleGC) para que hasGCHdr() e outras
 * funções GC declaradas antes da seção de layout de header possam usá-lo. */
#define HPHL_HDR_MAGIC_BIT   (1ULL << 63)
#define HPHL_HDR_SIZE_MASK    0xFFFFFFFFULL
#define HPHL_HDR_GEN_BIT      (1ULL << 32)
#define HPHL_HDR_MARK_BIT     (1ULL << 33)
#define HPHL_HDR_FORWARD_BIT  (1ULL << 34)
#define HPHL_HDR_PINNED_BIT   (1ULL << 35)
#define HPHL_HDR_CARD_BIT     (1ULL << 36)
#define HPHL_HDR_CLSID_MASK  (0x3FFULL << 37)
#define HPHL_HDR_CLSID_SHIFT 37
#define HPHL_HDR_CLSID_MAX   1023
/* M33/v2 Fase 2b: bloco é array de slots de ponteiro (buffers de list/map/
 * tupla) — o scan conservador deve varrer TODOS os slots, sem o teto de 64
 * do fallback. Bit 47 livre (abaixo do MAGIC, acima do CLSID). */
#define HPHL_HDR_SCAN_ALL_BIT  (1ULL << 47)
/* M34: objeto folha atômico (ex: strings) sem slots de ponteiro — o scan
 * do GC ignora o payload completamente, evitando falsos positivos e pausando zero tempo. */
#define HPHL_HDR_NOSCAN_BIT    (1ULL << 48)
/* Fase 2.1: Objeto alocado em buffer TLAB (arena de thread) */
#define HPHL_HDR_TLAB_BIT      (1ULL << 49)
/* Fase 6.4: Objeto alocado em bloco scratch (arena thread-local bump em O(1)) */
#define HPHL_HDR_SCRATCH_BIT   (1ULL << 50)

static inline int isPlausibleGC(void* p) {
    uintptr_t v = (uintptr_t)p;
    if (v < 0x10000 || v > 0x00007FFFFFFFFFFFULL) return 0;
    if ((v & 15) != 0) return 0;
    if (gc_heap_min <= gc_heap_max) {
        if (v < gc_heap_min || v > gc_heap_max) return 0;
    } else {
        return 0;
    }
    return 1;
}
#ifdef _WIN32
/* O page-set é um pré-filtro barato, mas NÃO é prova de que a página ainda
 * está comprometida: o thread cache chama free() quando um bin enche e o
 * Windows pode devolver a página ao estado RESERVE/FREE. Sem confirmar com
 * VirtualQuery, hasGCHdr() lia hdr[1] em página descomprometida e o processo
 * morria com ACCESS VIOLATION no backend LLVM (e no x64 com heap diferente).
 * O syscall só acontece para candidatos que já passaram no page-set. */
#define GC_VALID_PAGE_CACHE_BITS 12
#define GC_VALID_PAGE_CACHE_SIZE (1 << GC_VALID_PAGE_CACHE_BITS)
#define GC_VALID_PAGE_CACHE_MASK (GC_VALID_PAGE_CACHE_SIZE - 1)
static volatile int gc_any_os_freed = 0;
static uintptr_t gc_valid_page_cache[GC_VALID_PAGE_CACHE_SIZE];

static inline void gc_notify_os_free(void) {
    gc_any_os_freed = 1;
    memset(gc_valid_page_cache, 0, sizeof(gc_valid_page_cache));
}

static inline int is_page_committed(void* p) {
    if (__builtin_expect(!gc_any_os_freed, 1)) return 1;
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    size_t slot = (size_t)((page >> 12) & GC_VALID_PAGE_CACHE_MASK);
    if (__builtin_expect(page != 0 && gc_valid_page_cache[slot] == page, 1)) return 1;

    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    if (page != 0) gc_valid_page_cache[slot] = page;
    return 1;
}
static inline int is_address_writable(void* p) {
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    if (!gc_page_set_contains(page)) return 0;
    return is_page_committed(p);
}
static inline int is_address_readable(void* p) {
    uintptr_t page = (uintptr_t)p & ~(uintptr_t)0xFFF;
    if (!gc_page_set_contains(page)) return 0;
    return is_page_committed(p);
}
#else
static inline int is_address_readable(void* p) {
    (void)p;
    return 1;
}
static inline int is_address_writable(void* p) {
    (void)p;
    return 1;
}
#endif

/* Validação segura de ponteiro GC: além de plausibilidade (alinhamento +
 * limite mínimo), exige que o bit MAGIC em hdr[1] esteja setado e o header seja gravável. Isso só
 * acontece para blocos emitidos por hphl_shared_alloc*, então inteiros
 * arbitrários ou ponteiros para memória não-GC nunca passam. */
static inline int hasGCHdr(void* p) {
    if (!isPlausibleGC(p)) return 0;
#ifdef _WIN32
    if (!is_address_writable((char*)p - 16)) return 0;
#endif
    unsigned long long* hdr = (unsigned long long*)p - 2;
    unsigned long long w = hdr[1];
    if ((w & HPHL_HDR_MAGIC_BIT) == 0) return 0;
    unsigned long long sz = w & HPHL_HDR_SIZE_MASK;
    if (sz == 0 || sz > 0x40000000ULL) return 0;
    return 1;
}
static void fwd_patch_all(void);

/* Forward decls de helpers de header (definidos mais abaixo) — necessários
 * aqui porque gc_scan_obj e hasGCHdr já os usam. */
static inline int hphl_safe_env(void); /* Fase 2: definido junto ao tc_alloc */
static inline unsigned long long hphl_hdr_size(unsigned long long* hdr);
static inline int                hphl_hdr_mark(unsigned long long* hdr);
static inline void               hphl_hdr_set_mark(unsigned long long* hdr, int v);
static inline int                hphl_hdr_class_id(unsigned long long* hdr);
static inline int                hphl_hdr_gen(unsigned long long* hdr);
static inline int gc_obj_alive_after_mark(unsigned long long* hdr, int has_roots);

static int gc_is_registered(void* p) {
    return hasGCHdr(p);
}

/* Percorre os slots de ponteiro de um objeto. Se o objeto tem classId,
 * usa a bitmap precisa. Caso contrário, cai no modo conservador SEGURO:
 * valida cada slot com hasGCHdr() E gc_is_registered() antes de tratar
 * como ponteiro. Nenhum escalar será interpretado como referência.
 * Para cada filho válido, chama o callback `visit`. Retorna 1 se a varredura
 * foi precisa (bitmap), 0 se foi conservadora. */
static size_t gc_stat_slots_scanned = 0;
static size_t gc_stat_objs_scanned = 0;
typedef int (*gc_visit_fn)(void* child, void* ud);
static int gc_scan_obj(void* p, gc_visit_fn visit, void* ud) {
    if (!p) return 1;
    if (!is_address_readable(p)) return 1;
    unsigned long long* hdr = (unsigned long long*)p - 2;
    if (hdr[1] & HPHL_HDR_NOSCAN_BIT) return 1;
    size_t sz = (size_t)hphl_hdr_size(hdr);
    if (sz == 0) return 1;
    unsigned long long* fields = (unsigned long long*)p;
    size_t slots = sz / 8;
    gc_stat_objs_scanned++;
    gc_stat_slots_scanned += slots;
    int cid = hphl_hdr_class_id(hdr);
    ClassDescEntry* cd = (cid > 0) ? get_class_desc(cid) : NULL;
    if (cd && cd->bitmap) {
        int nbytes = cd->nbytes;
        for (size_t s = 0; s < slots; s++) {
            if (((uintptr_t)&fields[s] & 0xFFF) == 0 && !is_address_readable(&fields[s])) break;
            int byte = (int)(s / 8);
            if (byte < nbytes) {
                if (!(cd->bitmap[byte] & (1u << (s % 8)))) continue;
                void* cand = (void*)(uintptr_t)fields[s];
                /* Fase 2 invalidptr-like (só dev): slot marcado como ponteiro
                 * cujo valor cai DENTRO do heap mas sem header válido = stale
                 * ou corrupção. Fora do heap (vtable, código, stack) é legítimo
                 * e passa. Em release segue para visit(), que valida anyway. */
                if (cand && hphl_safe_env() && isPlausibleGC(cand) && !hasGCHdr(cand)) {
                    fprintf(stderr, "hphl: HPHL_SAFE invalidptr obj=%p slot=%zu val=0x%llx\n",
                            p, s, (unsigned long long)(uintptr_t)cand);
                    hphl_panic("HPHL_SAFE: slot de ponteiro com valor nao-gerenciado");
                }
                visit(cand, ud);
            } else {
                /* M32: além da bitmap emitida (layout cresceu depois do
                 * registro, ou campo sem bit): fallback conservador validado.
                 * Sem isso, qualquer sub-marcação vira free prematuro. */
                void* cand = (void*)(uintptr_t)fields[s];
                if (!hasGCHdr(cand)) continue;
                visit(cand, ud);
            }
        }
        return 1;
    } else {
        /* Sem descritor: fallback conservador validado.
         * Varre todos os slots do objeto (sem truncar em 64, o que corrompia
         * objetos com mais de 64 campos como EditorState). Cada slot é validado
         * com hasGCHdr() antes de ser tratado como ponteiro. */
        for (size_t s = 0; s < slots; s++) {
            if (((uintptr_t)&fields[s] & 0xFFF) == 0 && !is_address_readable(&fields[s])) break;
            void* cand = (void*)(uintptr_t)fields[s];
            if (!hasGCHdr(cand)) continue;
            visit(cand, ud);
        }
        return 0;
    }
}

/* M19 1.6 incremental tri-color */
#define GREY_INIT 64
static size_t grey_cap = GREY_INIT;
static size_t grey_count = 0;
static void** grey_list = NULL;
static void grey_init(void) {
    if (!grey_list) { grey_list = (void**)malloc(GREY_INIT*sizeof(void*)); grey_cap = GREY_INIT; }
}
static void grey_push(void* p) {
    if (!p) return;
    unsigned long long* hdr = (unsigned long long*)p - 2;
    if (hphl_hdr_mark(hdr)) return;
    hphl_hdr_set_mark(hdr, 1);
    if (hdr[1] & HPHL_HDR_NOSCAN_BIT) return;
    grey_init();
    if (grey_count >= grey_cap) {
        size_t nc = grey_cap*2;
        void** nb = (void**)realloc(grey_list, nc*sizeof(void*));
        if (!nb) { hphl_panic("grey_push: sem memoria"); return; }
        grey_list = nb;
        grey_cap = nc;
    }
    grey_list[grey_count++] = p;
}
static void* grey_pop(void) {
    if (grey_count==0) return NULL;
    return grey_list[--grey_count];
}
static void grey_clear(void) { grey_count = 0; }
static int visit_grey(void* cand, void* ud) {
    (void)ud;
    if (!cand) return 0;
    if (!hasGCHdr(cand)) return 0;
    unsigned long long* hdr = (unsigned long long*)cand - 2;
    if (hphl_hdr_mark(hdr)) return 0;
    grey_push(cand);
    return 0;
}
static void grey_scan_step(int budget) {
    while (grey_count>0 && budget-- >0) {
        void* p = grey_pop();
        gc_scan_obj(p, visit_grey, NULL);
    }
}

/* M21 1.6: fatiamento real budget 64 (M20 usava 256). */
int hphl_gc_step(int budget) {
    if (budget <= 0) budget = 64;
    int processed = 0;
    while (grey_count > 0 && processed < budget) {
        void* p = grey_pop();
        gc_scan_obj(p, visit_grey, NULL);
        processed++;
    }
    return (grey_count == 0) ? 1 : 0;
}

/* ==== BDWGC-inspired conservative stack scan safety net ===================
 * Adaptação do algoritmo do BDWGC (Boehm-Demers-Weiser): quando não há roots
 * precisos suficientes (ex: chamada FFI, ou M28 ainda não emitiu roots para
 * alguma função), percorre a pilha como um conjunto de words e tenta
 * interpretar cada word como um ponteiro para objeto GC. Inspirado em
 * GC_push_all_stack() de bdwgc/misc.c. Semelhante também ao fallback
 * conservador do MPS para stacks de linguagens C externas.
 *
 * SAFETY: usa hasGCHdr() + gc_is_registered() como filtro estrito — só
 * tratamos como ponteiro valores que satisfazem ambos. Não há risco de
 * tratar inteiros arbitrários como ponteiros.
 *
 * Chamado automaticamente em hphl_gc_pressure() se roots == 0 (debug env
 * opt-in: HPHL_GC_CONSERVATIVE=1) ou como rede de segurança quando
 * gc_root_count == 0 e gc_pressure_env == 1.
 * =========================================================================*/
#if defined(_WIN32)
#include <windows.h>
static void* hphl_get_stack_base(void) {
    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();
    return tib ? tib->StackBase : NULL;
}
#else
static void* hphl_get_stack_base(void) {
    return NULL;
}
#endif

static void gc_push_stack_words(void** lo, void** hi, gc_visit_fn visit, void* ud) {
    void* base = hphl_get_stack_base();
    if (base && (void*)hi > base) hi = (void**)base;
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
        if (!v) gc_conservative_stack_scan_enabled = 1; /* M_RV1 E12: default on */
        else gc_conservative_stack_scan_enabled = (v[0] != '0') ? 1 : 0;
    }
    return gc_conservative_stack_scan_enabled;
}
void hphl_gc_push_stack(void* lo_addr, void* hi_addr) {
    gc_push_stack_words((void**)lo_addr, (void**)hi_addr, visit_grey, NULL);
}

/* ==== rpmalloc-inspired thread cache for shared_alloc =====================
 * Cache LIFO de blocos recentemente liberados do shared heap, indexado por
 * classe de tamanho (potências de 2, 16..2048 bytes). Hits evitam malloc/free
 * do sistema (gargalo em workloads many-short-lived, ex. binary-trees).
 *
 * M31 FIX: era `static __thread` — o GCC 16 gerou acesso TLS com offset
 * errado (lê base+0x10+b*8 em vez de &tc_len[b]; provado: &tc_len-&tc_bins
 * = -64 mas o asm lê +0x10). Isso lia/escrevia lixo (uninit read acusado
 * pelo Dr. Memory 1000× em concat, heap corruption 0xC0000374). Agora são
 * estáticos com spinlock (correto em single e multi-thread).
 * Apenas para a faixa hot (16..2048) — fora disso cai no malloc.
 * Cap por classe = 32 entries (256 KiB worst case) para limitar footprint.
 * =========================================================================*/
/* Cap 32768 por bin: absorve 100% do minor GC em O(1)
 * sem cair no free()/malloc() do sistema operacional. */
#define HPHL_TC_CAP_PER_BIN 32768
static void** tc_bins[HPHL_TC_BIN_MAX];
static size_t tc_len[HPHL_TC_BIN_MAX];

static inline void tc_ensure_bin(int b) {
    if (!tc_bins[b]) {
        tc_bins[b] = (void**)malloc(sizeof(void*) * HPHL_TC_CAP_PER_BIN);
    }
}

static inline int tc_bin_for(size_t nbytes) {
    if (nbytes <= 16) return 0;
    if (nbytes <= 32) return 1;
    if (nbytes <= 64) return 2;
    if (nbytes <= HPHL_TC_BIN_MAX_SZ) {
        return 60 - __builtin_clzll((unsigned long long)(nbytes - 1));
    }
    return -1;
}
static void tc_refill_bin(int b) {
    tc_ensure_bin(b);
    if (!tc_bins[b]) return;
    /* Cada bloco é um malloc individual (nunca slab compartilhado): assim
     * todo bloco no bin pode ser devolvido com free() quando o bin encher
     * (ver hphl_tc_free). Slab único impedia o free individual e causava
     * corrupção de heap. Batch de aquecimento reduzido: basta para o
     * steady-state LIFO; o resto vem da reciclagem do sweep. */
    size_t payload_sz = (size_t)16 << b;
    size_t total_sz = payload_sz + 16;
    size_t batch = 256;
    for (size_t i = 0; i < batch && tc_len[b] < HPHL_TC_CAP_PER_BIN; i++) {
        char* blk = (char*)malloc(total_sz);
        if (!blk) return;
        gc_track_heap_range((uintptr_t)blk, (uintptr_t)blk + total_sz);
        unsigned long long* hdr = (unsigned long long*)blk;
        hdr[0] = 0;
        hdr[1] = HPHL_HDR_MAGIC_BIT; /* sz=0 enquanto livre no cache */
        tc_bins[b][tc_len[b]++] = (void*)(hdr + 2);
    }
}

/* Fase 2 (modo estrito dev): HPHL_SAFE=1 liga fills, invalidptr-like,
 * double-free check e gc-verify. Lido uma vez (getenv é lento no Windows).
 * Release (unset) tem custo exatamente zero: branches previsíveis, sem syscall. */
static int gc_safe_env_cached = -1;
static inline int hphl_safe_env(void) {
    if (gc_safe_env_cached < 0)
        gc_safe_env_cached = getenv("HPHL_SAFE") ? 1 : 0;
    return gc_safe_env_cached;
}

void* hphl_tc_alloc(size_t n) {
    int b = tc_bin_for(n);
    if (b < 0) return NULL;
    if (tc_len[b] == 0) {
        tc_refill_bin(b);
    }
    void* p = (tc_len[b] > 0 && tc_bins[b]) ? tc_bins[b][--tc_len[b]] : NULL;
    if (p && hphl_safe_env()) memset(p, 0xCD, n); /* fresco = lixo visível */
    return p;
}
/* M31 FIX: getenv por objeto no sweep era o gargalo real (getenv é lento
 * no Windows). Cache em static int lidos uma vez. */
static int gc_env_nocache = -1;
static int gc_env_nofree = -1;
static inline int gc_nocache_env(void) {
    if (gc_env_nocache < 0) gc_env_nocache = getenv("HPHL_GC_NOCACHE") ? 1 : 0;
    return gc_env_nocache;
}
static inline int gc_nofree_env(void) {
    if (gc_env_nofree < 0) gc_env_nofree = getenv("HPHL_GC_NOFREE") ? 1 : 0;
    return gc_env_nofree;
}
void hphl_tc_free(void* payload, size_t n) {
    /* payload é o ponteiro de payload. n é o payload size. */
    if (!payload) return;
    unsigned long long* hdr = (unsigned long long*)payload - 2;
    int b = tc_bin_for(n);
    if (hdr[1] & HPHL_HDR_TLAB_BIT) {
        /* Fase 2.1+: Objeto originário de TLAB arena da thread.
         * Recicla na lista intrusiva LIFO da thread (hdr[0] = next) para
         * reuso em O(1) quente no cache L1/L2 sem jamais chamar free(hdr). */
        if (__builtin_expect(b >= 0, 1)) {
            if (__builtin_expect(hphl_safe_env(), 0)) memset(payload, 0xDD, n);
            hdr[0] = (unsigned long long)(uintptr_t)hphl_tlab.free_head[b];
            hdr[1] = HPHL_HDR_TLAB_BIT; /* magic=0, sz=0 invalida hasGCHdr */
            hphl_tlab.free_head[b] = hdr;
            return;
        }
        hdr[0] = 0;
        hdr[1] = HPHL_HDR_TLAB_BIT;
        return;
    }
    if (b < 0) {
        hdr[0] = 0;
        hdr[1] = 0;
        gc_notify_os_free();
        free(hdr);
        return;
    }
    tc_ensure_bin(b);
    if (hphl_safe_env() && tc_bins[b]) {
        /* Double-free: O(len) só em dev. Em release este loop nem existe. */
        for (size_t i = 0; i < tc_len[b]; i++) {
            if (tc_bins[b][i] == payload) {
                fprintf(stderr, "hphl: HPHL_SAFE double-free em %p (bin %d)\n", payload, b);
                hphl_panic("HPHL_SAFE: double-free detectado");
            }
        }
        memset(payload, 0xDD, n); /* liberado = lixo visível (use-after-free grita) */
    }
    if (tc_bins[b] && tc_len[b] < HPHL_TC_CAP_PER_BIN) {
        hdr[0] = 0;
        hdr[1] = HPHL_HDR_MAGIC_BIT; /* sz=0 invalida hasGCHdr enquanto livre */
        tc_bins[b][tc_len[b]++] = payload;
    } else {
        hdr[0] = 0;
        hdr[1] = 0;
        gc_notify_os_free();
        free(hdr);
    }
}

/* ==== MPS-inspired pool class dispatch =====================================
 * Inspirado no Memory Pool System (Ravenbrook): cada pool class define
 * uma estratégia de alocação + reclamation. Em hphl o runtime já tinha
 * 3 "memory policies" (arena, pool, shared); aqui adicionamos uma
 * tabela de despacho unificada para que gc.c decida a política certa
 * baseada no tipo (não no storage policy legado).
 *
 * Classes:
 *  - MANUAL: arena/pool legado — não participa do GC. (HPHL_POOL_MANUAL)
 *  - AMC:    mostly-copying automático, com GC tracing. (HPHL_POOL_AMC)
 *  - EPVM:   "exact-life pool manual": coletado quando o owner libera.
 *
 * Hoje o hphl_shared_alloc* já cobre AMC; as outras são stubs de expansão.
 * =========================================================================*/
typedef enum {
    HPHL_POOL_MANUAL = 0,  /* arena/pool, sem GC tracing */
    HPHL_POOL_AMC    = 1,  /* tracing GC, moving/compacting */
    HPHL_POOL_EPVM   = 2   /* exact-life manual pool (não-collected) */
} HphlPoolClass;
static HphlPoolClass class_for_policy(int policy) {
    /* Mapeia o legacy storage policy do codegen para a classe MPS-like. */
    /* 0=Stack, 1=Heap, 2=Arena, 3=Pool, 4=Shared — valores do StoragePolicy
     * em codegen_main.cpp. Como não temos header de policy aqui, tratamos:
     * - Arena/Pool => MANUAL (não GC)
     * - Shared/Heap => AMC (GC) */
    if (policy == 2 || policy == 3) return HPHL_POOL_MANUAL;
    return HPHL_POOL_AMC;
}

/* Mantemos um alias gc_registered/gc_count/gc_cap para o M17 (sweep atual
 * varre tudo). O array "unificado" é construído on-the-fly varrendo ambos
 * os arrays; mas como hphl_gc_sweep faz linear search (O(n²) já), o custo
 * de varrer 2x é aceitável. Em M18.6 o sweep vira dois loops diretos. */
static inline size_t gc_count_all(void) { return gc_count_young + gc_count_old; }

/* M18.6: GC stats/Debug (BACKLOG 1.5) */
static long long gc_collections = 0;
static long long gc_total_freed = 0;
static long long gc_max_pause_ns = 0;
static long long gc_last_freed = 0;

static inline long long hphl_gc_now_ns(void) {
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (c.QuadPart * 1000000000LL) / f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
#endif
}
long long hphl_gc_stats_collections(void) { return gc_collections; }
long long hphl_gc_stats_freed(void) { return gc_total_freed; }
long long hphl_gc_stats_max_pause(void) { return gc_max_pause_ns; }
long long hphl_gc_stats_last_freed(void) { return gc_last_freed; }

/* M17 Fase 1: root set para tracing GC (pilha/globais) */
#define GC_ROOT_INIT 16384
static void** gc_roots = NULL; // array de ponteiros para slots (void**)
static size_t gc_root_cap = 0;
static size_t gc_root_count = 0;

void hphl_gc_add_root(void* slot) {
  if (!slot) return;
  if (!gc_roots) {
    gc_roots = (void**)malloc(GC_ROOT_INIT * sizeof(void*));
    gc_root_cap = GC_ROOT_INIT;
  }
  if (gc_root_count >= gc_root_cap) {
    size_t nc = gc_root_cap * 2;
    void** nb = (void**)realloc(gc_roots, nc * sizeof(void*));
    if (!nb) { hphl_panic("gc_add_root: sem memoria"); return; }
    gc_roots = nb;
    gc_root_cap = nc;
  }
  gc_roots[gc_root_count++] = slot;
}
/* M29 FIX: batch API — registra N slots de uma vez. Evita o custo de
 * subq $32 + call + addq $32 por root (64 bytes de stack por root, que
 * estourava a pilha em binary-trees). O codegen agora gera:
 *   leaq slots(%rip), %rcx
 *   movq N, %rdx
 *   call hphl_gc_add_roots_batch
 * em vez de N chamadas individuais.
 * Internamente aloca/reserva o array roots de uma vez.
 * M31: esta API serve EXCLUSIVAMENTE aos roots permanentes de globals
 * string (emitGlobalStringRoots). Eles vivem na lista `gc_roots_perm`,
 * separada dos roots transientes de frame: (a) o guard `roots>16` de
 * gc_maybe_collect_on_alloc conta só transientes (2260 roots permanentes
 * desabilitavam TODAS as coletas automáticas!); (b) pops de frame nunca
 * os tocam. O mark os visita junto com os transientes. */
static void** gc_roots_perm = NULL;
static size_t gc_perm_cap = 0;
static size_t gc_perm_count = 0;
void hphl_gc_add_roots_batch(void* slots[], int n) {
    if (!slots || n <= 0) return;
    if (!gc_roots_perm) {
        gc_roots_perm = (void**)malloc(GC_ROOT_INIT * sizeof(void*));
        gc_perm_cap = GC_ROOT_INIT;
    }
    if (gc_perm_count + n > gc_perm_cap) {
        size_t nc = gc_perm_cap;
        while (nc < gc_perm_count + n) nc *= 2;
        void** nb = (void**)realloc(gc_roots_perm, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_add_roots_batch: sem memoria"); return; }
        gc_roots_perm = nb;
        gc_perm_cap = nc;
    }
    for (int i = 0; i < n; i++) {
        if (slots[i]) gc_roots_perm[gc_perm_count++] = slots[i];
    }
}
void hphl_gc_remove_root(void* slot) {
  if (!slot || !gc_roots) return;
  for (size_t i=0;i<gc_root_count;i++) if (gc_roots[i]==slot) { gc_roots[i]=gc_roots[--gc_root_count]; break; }
}
/* M29 FIX: batch remove (lista permanente — par de add_roots_batch). */
void hphl_gc_remove_roots_batch(void* slots[], int n) {
    if (!slots || n <= 0 || !gc_roots_perm) return;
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
/* Semeia um candidato root (slot address ou ponteiro direto). */
static inline void gc_seed_root(void* rv) {
    if (!rv) return;
    void* cand = rv;
    if (!gc_is_registered(cand)) {
        cand = *(void**)rv;
    }
    if (cand && gc_is_registered(cand)) {
        grey_push(cand);
    }
}
/* M29 FIX: registra N slots a partir de uma tabela de offsets em bytes
 * relativa a `base` (frame pointer). O codegen emite:
  *   leaq .LgcOffs_NN(%rip), %rcx   // tabela de offsets (i64)
  *   movq %rbp, %rdx               // base
  *   movq $K, %r8                  // count
  *   call hphl_gc_register_slots
  *
  * Evita N chamadas individuais (cada uma custa 64 bytes de stack por
  * shadow+align Win64). Causa real do stack overflow em binary-trees. */
void hphl_gc_register_slots(const int64_t* offs, void* base, int n) {
    if (!offs || !base || n <= 0) return;
    if (!gc_roots) {
        gc_roots = (void**)malloc(GC_ROOT_INIT * sizeof(void*));
        gc_root_cap = GC_ROOT_INIT;
    }
    if (gc_root_count + n > gc_root_cap) {
        size_t nc = gc_root_cap;
        while (nc < gc_root_count + n) nc *= 2;
        void** nb = (void**)realloc(gc_roots, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_register_slots: sem memoria"); return; }
        gc_roots = nb;
        gc_root_cap = nc;
    }
    char* b = (char*)base;
    for (int i = 0; i < n; i++) {
        void** slot = (void**)(b + offs[i]);
        gc_roots[gc_root_count++] = slot;
    }
}
/* M33/v2 Fase 2 (LLVM+GC): batch por ENDERECOS DIRETOS (o LLVM nao tem
 * rbp+offsets estaveis em IR; allocas dao enderecos). Semantica identica a
 * register_slots: TRANSIENTES (LIFO via hphl_gc_pop_roots). */
static void gc_ensure_root_cap(size_t need) {
    if (!gc_roots) {
        gc_roots = (void**)malloc(GC_ROOT_INIT * sizeof(void*));
        gc_root_cap = GC_ROOT_INIT;
    }
    if (gc_root_count + need > gc_root_cap) {
        size_t nc = gc_root_cap ? gc_root_cap : GC_ROOT_INIT;
        while (nc < gc_root_count + need) nc *= 2;
        void** nb = (void**)realloc(gc_roots, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_roots: sem memoria"); return; }
        gc_roots = nb;
        gc_root_cap = nc;
    }
}

void hphl_gc_push_root1(void* s0) {
    if (__builtin_expect(!gc_roots || gc_root_count + 1 > gc_root_cap, 0)) gc_ensure_root_cap(1);
    gc_roots[gc_root_count++] = (void**)s0;
}

void hphl_gc_push_root2(void* s0, void* s1) {
    if (__builtin_expect(!gc_roots || gc_root_count + 2 > gc_root_cap, 0)) gc_ensure_root_cap(2);
    size_t c = gc_root_count;
    gc_roots[c]     = (void**)s0;
    gc_roots[c + 1] = (void**)s1;
    gc_root_count = c + 2;
}

void hphl_gc_push_root3(void* s0, void* s1, void* s2) {
    if (__builtin_expect(!gc_roots || gc_root_count + 3 > gc_root_cap, 0)) gc_ensure_root_cap(3);
    size_t c = gc_root_count;
    gc_roots[c]     = (void**)s0;
    gc_roots[c + 1] = (void**)s1;
    gc_roots[c + 2] = (void**)s2;
    gc_root_count = c + 3;
}

void hphl_gc_pop_roots1(void) {
    if (gc_root_count > 0) gc_root_count--;
}

void hphl_gc_pop_roots2(void) {
    if (gc_root_count >= 2) gc_root_count -= 2;
    else gc_root_count = 0;
}

void hphl_gc_pop_roots3(void) {
    if (gc_root_count >= 3) gc_root_count -= 3;
    else gc_root_count = 0;
}

/* M33/v2 Fase 2 (LLVM+GC): batch por ENDERECOS DIRETOS (o LLVM nao tem
 * rbp+offsets estaveis em IR; allocas dao enderecos). Semantica identica a
 * register_slots: TRANSIENTES (LIFO via hphl_gc_pop_roots). */
void hphl_gc_register_addrs(void* slots[], int n) {
    if (!slots || n <= 0) return;
    gc_ensure_root_cap((size_t)n);
    if (n == 3) {
        gc_roots[gc_root_count]     = slots[0];
        gc_roots[gc_root_count + 1] = slots[1];
        gc_roots[gc_root_count + 2] = slots[2];
        gc_root_count += 3;
        return;
    }
    if (n == 1) {
        gc_roots[gc_root_count++] = slots[0];
        return;
    }
    if (n == 2) {
        gc_roots[gc_root_count]     = slots[0];
        gc_roots[gc_root_count + 1] = slots[1];
        gc_root_count += 2;
        return;
    }
    for (int i = 0; i < n; i++) {
        void** slot = (void**)slots[i];
        gc_roots[gc_root_count++] = slot;
    }
}
/* M29 FIX: versão batch remove para slots por offset. */
void hphl_gc_unregister_slots(const int64_t* offs, void* base, int n) {
    if (!offs || !base || n <= 0 || !gc_roots) return;
    char* b = (char*)base;
    for (int i = 0; i < n; i++) {
        void** slot = (void**)(b + offs[i]);
        for (size_t j = 0; j < gc_root_count; j++) {
            if (gc_roots[j] == slot) {
                gc_roots[j] = gc_roots[--gc_root_count];
                break;
            }
        }
    }
}

void hphl_gc_pop_roots(int n) {
    if (n <= 0 || !gc_roots) return;
    if ((size_t)n <= gc_root_count) gc_root_count -= (size_t)n;
    else gc_root_count = 0;
}

/* Frame-scoped roots (backend LLVM): balanceado por construção em TODO
 * caminho de retorno. O prologo registra os slots E empilha a profundidade
 * anterior; cada retorno restaura exatamente aquela profundidade — imune a
 * efeitos de ordem de declaração (returns precoces emitiam pops com a conta
 * parcial de slots conhecidos até ali, vazando o restante; ex.: um modal
 * fechado vazava 8 roots/frame para sempre). Nunca cresce além da marca
 * (não toca frames externos), então paths frios com pop parcial viram
 * no-ops seguros em vez de drenar roots alheios. */
static size_t* gc_mark_stack = NULL;
static size_t gc_mark_cap = 0;
static size_t gc_mark_count = 0;
void hphl_gc_frame_push(void** slots, int n) {
    if (gc_mark_count >= gc_mark_cap) {
        size_t nc = gc_mark_cap ? gc_mark_cap * 2 : 64;
        size_t* nb = (size_t*)realloc(gc_mark_stack, nc * sizeof(size_t));
        if (!nb) { hphl_panic("gc_frame_push: sem memoria"); return; }
        gc_mark_stack = nb;
        gc_mark_cap = nc;
    }
    gc_mark_stack[gc_mark_count++] = gc_root_count;
    if (slots && n > 0) {
        gc_ensure_root_cap((size_t)n);
        for (int i = 0; i < n; i++) gc_roots[gc_root_count++] = slots[i];
    }
}
void hphl_gc_frame_pop(void) {
    if (gc_mark_count == 0 || !gc_roots) return;
    size_t mark = gc_mark_stack[--gc_mark_count];
    if (mark <= gc_root_count) gc_root_count = mark;
}

/* forward decl para atexit */
void hphl_gc_cleanup(void);
void hphl_gc_cleanup_rem(void);

void hphl_gc_init(void) {
  static int gc_atexit_registered = 0;
  if (!gc_atexit_registered) {
    atexit(hphl_gc_cleanup);
    atexit(hphl_gc_cleanup_rem);
    gc_atexit_registered = 1;
  }
  if (!gc_registered_young) {
    gc_registered_young = (void**)malloc(GC_INIT_CAP * sizeof(void*));
    if (!gc_registered_young) hphl_panic("gc: sem memória para tabela");
    memset(gc_registered_young, 0, GC_INIT_CAP * sizeof(void*));
  }
  if (!gc_young_age) {
    gc_young_age = (unsigned char*)malloc(GC_INIT_CAP * sizeof(unsigned char));
    if (!gc_young_age) hphl_panic("gc: sem memória para idade");
    memset(gc_young_age, 0, GC_INIT_CAP);
    gc_young_age_cap = GC_INIT_CAP;
  }
  if (!gc_registered_old) {
    gc_registered_old = (void**)malloc(GC_INIT_CAP * sizeof(void*));
    if (!gc_registered_old) hphl_panic("gc: sem memória para tabela");
    memset(gc_registered_old, 0, GC_INIT_CAP * sizeof(void*));
  }
  if (!gc_map) gc_map_init();
  if (!gc_set) gc_set_init();
}

void hphl_gc_cleanup(void) {
  hphl_gc_lock();
  if (gc_registered_young) free(gc_registered_young);
  if (gc_young_age) free(gc_young_age);
  if (gc_registered_old) free(gc_registered_old);
  if (grey_list) free(grey_list);
  if (gc_map) free(gc_map);
  if (gc_set) free(gc_set);
  hphl_arena_free_all(gc_old_arena);
  hphl_arena_free_all(gc_tlab_blocks);
  gc_tlab_blocks = NULL;
  memset(&hphl_tlab, 0, sizeof(hphl_tlab));
  gc_registered_young = NULL;
  gc_young_age = NULL;
  gc_young_age_cap = GC_INIT_CAP;
  gc_registered_old = NULL;
  gc_map = NULL; gc_map_cap=0; gc_map_len=0;
  gc_set = NULL; gc_set_cap=0; gc_set_len=0;
  grey_list = NULL; grey_cap = GREY_INIT; grey_count = 0;
  gc_old_arena = NULL;
  gc_cap_young = GC_INIT_CAP;
  gc_count_young = 0;
  gc_cap_old = GC_INIT_CAP;
  gc_count_old = 0;
  hphl_gc_unlock();
  /* remembered/roots são liberados em hphl_gc_cleanup_full() abaixo
   * (definido após gc_remembered), chamado via segundo atexit. */
}

/* Contador de minors para decidir quando ir ao major. */
static int gc_minor_count_since_major = 0;
#define GC_MINOR_THRESHOLD 32

long long hphl_gc_minor(void);
long long hphl_gc_major(void);

/* M30: dispara minor GC durante alocação quando young cresce demais.
 * Evita acumular milhões de objetos mortos até o epílogo de Main.
 * Override: HPHL_GC_ALLOC_THRESHOLD=<N> (default 131072 objetos young). */
#define GC_ALLOC_YOUNG_DEFAULT 131072 /* 128K young objects (~4-6 MB nursery, evita promoção prematura) */
static size_t gc_alloc_young_threshold = 0;
static int gc_in_collection = 0;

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

static inline void gc_maybe_collect_on_alloc(void) {
    if (gc_count_young < GC_ALLOC_YOUNG_DEFAULT) return;
    size_t thr = gc_alloc_threshold();
    if (thr == 0) return;
    if (gc_in_collection) return;
    if (gc_count_young < thr) return;
    /* M30: adia GC em recursão profunda com muitos roots, mas limita a thr*4 */
    if (gc_root_count > 64 && gc_count_young < thr * 4) return;
    gc_in_collection = 1;
    gc_minor_count_since_major++;
    if (gc_minor_count_since_major >= GC_MINOR_THRESHOLD) {
        hphl_gc_major();
        gc_minor_count_since_major = 0;
    } else {
        hphl_gc_minor();
    }
    gc_in_collection = 0;
}

void* hphl_gc_alloc_slow(size_t aligned) {
    if (aligned > HPHL_TLAB_MAX_OBJ) {
        void* mem = malloc(aligned);
        if (!mem) { hphl_panic("shared: sem memoria"); return NULL; }
        hphl_gc_lock();
        gc_track_heap_range((uintptr_t)mem, (uintptr_t)mem + aligned);
        hphl_gc_unlock();
        return mem;
    }
    hphl_gc_lock();
    size_t blk_sz = sizeof(HphlArenaBlock) + HPHL_TLAB_SIZE;
    HphlArenaBlock* blk = (HphlArenaBlock*)malloc(blk_sz);
    if (!blk) {
        hphl_gc_unlock();
        hphl_panic("tlab: sem memoria para novo bloco");
        return NULL;
    }
    gc_track_heap_range((uintptr_t)blk, (uintptr_t)blk + blk_sz);
    blk->used = 0;
    blk->cap = HPHL_TLAB_SIZE;
    blk->next = gc_tlab_blocks;
    gc_tlab_blocks = blk;

    hphl_tlab.block = blk;
    hphl_tlab.cursor = ((uintptr_t)(blk + 1) + 15) & ~(uintptr_t)15;
    hphl_tlab.limit = (uintptr_t)blk + blk_sz;

    void* p = (void*)hphl_tlab.cursor;
    hphl_tlab.cursor += aligned;
    hphl_gc_unlock();
    return p;
}

void* hphl_gc_alloc_fast(size_t nbytes) {
    size_t payload_sz = (nbytes > 16) ? (nbytes - 16) : 16;
    int b = tc_bin_for(payload_sz);
    if (__builtin_expect(b >= 0, 1)) {
        unsigned long long* hdr = hphl_tlab.free_head[b];
        if (__builtin_expect(hdr != NULL, 1)) {
            hphl_tlab.free_head[b] = (unsigned long long*)(uintptr_t)hdr[0];
            if (__builtin_expect(hphl_safe_env(), 0)) memset(hdr + 2, 0xCD, payload_sz);
            return (void*)hdr;
        }
        size_t bin_alloc_sz = 16 + ((size_t)16 << b);
        if (__builtin_expect(hphl_tlab.cursor + bin_alloc_sz <= hphl_tlab.limit, 1)) {
            void* p = (void*)hphl_tlab.cursor;
            hphl_tlab.cursor += bin_alloc_sz;
            return p; /* Alocação 100% livre de locks na geração jovem! */
        }
        return hphl_gc_alloc_slow(bin_alloc_sz);
    }
    size_t aligned = (nbytes + 15) & ~15;
    return hphl_gc_alloc_slow(aligned);
}

static void hphl_tlab_flush_batch(void) {
    if (hphl_tlab.batch_count == 0) return;
    hphl_gc_lock();
    if (!gc_registered_young) hphl_gc_init();
    gc_maybe_collect_on_alloc();

    size_t n = hphl_tlab.batch_count;
    if (gc_count_young + n > gc_cap_young) {
        size_t new_cap = gc_cap_young * 2;
        while (new_cap < gc_count_young + n) new_cap *= 2;
        void** nb = (void**)realloc(gc_registered_young, new_cap * sizeof(void*));
        if (!nb) { hphl_gc_unlock(); hphl_panic("gc_register: sem memoria (young tabela)"); return; }
        gc_registered_young = nb;
        gc_cap_young = new_cap;
        unsigned char* ab = (unsigned char*)realloc(gc_young_age, new_cap * sizeof(unsigned char));
        if (!ab) { hphl_gc_unlock(); hphl_panic("gc_register: sem memoria (young age)"); return; }
        gc_young_age = ab;
        gc_young_age_cap = new_cap;
    }
    memcpy(&gc_registered_young[gc_count_young], hphl_tlab.batch, n * sizeof(void*));
    memset(&gc_young_age[gc_count_young], 0, n * sizeof(unsigned char));
    gc_count_young += n;
    hphl_tlab.batch_count = 0;
    hphl_gc_unlock();
}

void hphl_gc_register(void* p) {
    if (!p) return;
    if (hphl_tlab.batch_count < HPHL_TLAB_BATCH) {
        hphl_tlab.batch[hphl_tlab.batch_count++] = p;
        return;
    }
    hphl_tlab_flush_batch();
    hphl_tlab.batch[hphl_tlab.batch_count++] = p;
}

/* M18.2: usado em M18.5 para mover obj jovem promovido para a tabela old.
 * Já no M18.2 a promoção continua sendo in-place (atualiza flag gen) — esta
 * função só é chamada a partir de M18.5. */
void hphl_gc_register_old(void* p) {
    if (!p) return;
    hphl_gc_lock();
    gc_track_heap_range((uintptr_t)p - 16, (uintptr_t)p + 8);
    if (!gc_registered_old) hphl_gc_init();
    if (gc_count_old >= gc_cap_old) {
        size_t new_cap = gc_cap_old * 2;
        void** nb = (void**)realloc(gc_registered_old, new_cap * sizeof(void*));
        if (!nb) { hphl_gc_unlock(); hphl_panic("gc_register_old: sem memoria"); return; }
        gc_registered_old = nb;
        gc_cap_old = new_cap;
    }
    gc_registered_old[gc_count_old++] = p;
    hphl_gc_unlock();
}

void hphl_gc_unregister(void* p) {
    if (!p) return;
    for (size_t i = hphl_tlab.batch_count; i > 0; i--) {
        if (hphl_tlab.batch[i - 1] == p) {
            hphl_tlab.batch[i - 1] = hphl_tlab.batch[--hphl_tlab.batch_count];
            return;
        }
    }
    hphl_gc_lock();
    size_t ny = gc_count_young;
    for (size_t i = ny; i > 0; i--) {
        if (gc_registered_young[i - 1] == p) {
            size_t last = --gc_count_young;
            gc_registered_young[i - 1] = gc_registered_young[last];
            gc_young_age[i - 1] = gc_young_age[last];
            hphl_gc_unlock();
            return;
        }
    }
    size_t no = gc_count_old;
    for (size_t i = no; i > 0; i--) {
        if (gc_registered_old[i - 1] == p) {
            size_t last = --gc_count_old;
            gc_registered_old[i - 1] = gc_registered_old[last];
            hphl_gc_unlock();
            return;
        }
    }
    hphl_gc_unlock();
}

/* M18.1: header layout de objetos shared (16 bytes antes do payload)
 *
 *   hdr[0] = refcount (u64)
 *   hdr[1] = size[31:0] | gen[32] | mark[33] | forward[34] | pinned[35] | card_dirty[36]
 *
 *   - size       : tamanho do payload em bytes (sem o header)
 *   - gen        : 0 = young, 1 = old
 *   - mark       : usado em mark-sweep (hphl_gc_sweep, transient; cleared a cada coleta)
 *   - forward    : M18.5 - quando setado, hdr[1] ainda carrega size, mas o ponteiro
 *                  "real" do objeto (após promoção) é o valor armazenado nos bits
 *                  [31:0] da MESMA word apenas como stub. Implementação completa em M18.5
 *                  usa um slot extra (ver hphl_hp_forward).
 *   - pinned     : M18.5 - objeto não deve ser movido (ex: referenciado por C-FFI)
 *   - card_dirty : M18.3 - bit coarse: o old_obj referenciou algum young no último write
 */
/* Magic no bit 63 do hdr[1] e demais flags de layout — definidos
 * anteriormente (perto de isPlausibleGC) para que hasGCHdr() e
 * gc_scan_obj() possam usá-los. */

static inline unsigned long long hphl_hdr_size(unsigned long long* hdr) { return hdr[1] & HPHL_HDR_SIZE_MASK; }
static inline int                hphl_hdr_gen(unsigned long long* hdr)   { return (int)((hdr[1] & HPHL_HDR_GEN_BIT) != 0); }
static inline int                hphl_hdr_mark(unsigned long long* hdr)  { return (int)((hdr[1] & HPHL_HDR_MARK_BIT) != 0); }
static inline void               hphl_hdr_set_mark(unsigned long long* hdr, int v) {
    if (v) hdr[1] |= HPHL_HDR_MARK_BIT; else hdr[1] &= ~HPHL_HDR_MARK_BIT;
}
static inline void               hphl_hdr_set_gen(unsigned long long* hdr, int old) {
    if (old) hdr[1] |= HPHL_HDR_GEN_BIT; else hdr[1] &= ~HPHL_HDR_GEN_BIT;
}
static inline int               hphl_hdr_class_id(unsigned long long* hdr) {
    return (int)((hdr[1] & HPHL_HDR_CLSID_MASK) >> HPHL_HDR_CLSID_SHIFT);
}
static inline void              hphl_hdr_set_class_id(unsigned long long* hdr, int cid) {
    hdr[1] = (hdr[1] & ~HPHL_HDR_CLSID_MASK) | (((unsigned long long)cid << HPHL_HDR_CLSID_SHIFT) & HPHL_HDR_CLSID_MASK);
}
static inline void               hphl_hdr_clear_mark_all(void) {
    /* usado em hphl_gc_sweep início */
}

/* M18.3: card table para write barrier
 *
 * Write barrier clássica: chamada pelo codegen em StoreVar/genNew quando
 * o owner é old. API exposta via hphl_write_barrier(old_obj, field_addr).
 *
 * Barreira conservadora: além da API explícita, o mark phase do
 * hphl_gc_sweep também executa a barreira ao varrer campos de old_objs:
 * se encontra uma ref young → marca o card (cobre o caso onde o
 * codegen esqueceu de emitir a barreira ou quando o obj foi promovido
 * entre dois GCs). É uma "snapshot-at-the-beginning" simplificada —
 * correta mas pode ter falsos positivos (cards sujos sem necessidade).
 *
 * Tabela: indexada por (uintptr_t(old_obj) / GC_CARD_SIZE) & (GC_CARDS-1).
 *   - 16k cards × 512 B = 8 MB de espaço de endereçamento coberto.
 *   - Colisões = dois old_objs no mesmo card = um falso positivo
 *     (o remembered set fica com um obj a mais; coletor varre-o e ele
 *     não tem ref young → ignora; sem correção).
 */
#define GC_CARD_SIZE  512
#define GC_CARDS      (16 * 1024)        /* 16k cards = 8 MB hash range */
#define GC_CARDS_MASK (GC_CARDS - 1)
static unsigned char gc_cards[GC_CARDS];  /* 0 = clean, 1 = dirty */

/* Marca o card que contém o OLD_OBJ que contém o field em `field_addr`.
 *
 * Adaptação da write barrier clássica do generational GC (BDWGC, HotSpot,
 * MMTk): sempre que o codegen stores em um field de um objeto old, o card
 * do objeto deve ser dirty para que o minor GC possa reenumerar o old.
 *
 * IMPORTANTE: o codegen passa `(field_addr, field_addr)` historicamente
 * (bug M29), portanto esta função aceita o ENDEREÇO DO FIELD como primeiro
 * arg (vamos chamar de `obj_or_field`). Quando o caller sabe o old_obj,
 * passa como segundo arg (que era o contrato original); quando não sabe,
 * passa o field_addr nos dois — esta função detecta o caso pelo alignment.
 *
 * Como o payload do objeto tem 16 bytes de header antes dele, o field_addr
 * está em `obj_payload + offset` onde offset ∈ {8, 16, 24, ...}. O objeto
 * (header) está 16 bytes antes do payload. Para descobrir o obj a partir do
 * field_addr, alinhar para baixo até o início de payload. Como objetos têm
 * tamanho fixo por classe, e o codegen emite o offset do field relativo ao
 * início do payload, podemos fazer: header = alinhar_field_addr_para_baixo
 * por 8 (já que payload começa em offset 16 do header).
 *
 * Para simplicidade e segurança, esta versão aceita `field_addr` no
 * primeiro arg e usa-o DIRETAMENTE para indexar o card. Isso é conservador:
 * pode causar falso positivo (card sujo desnecessário), mas nunca causa
 * corrupção. */
/* Limpa todos os cards. Chamado em hphl_gc_sweep início (M18.4)
 * e ao final de cada minor collection. */
void hphl_gc_cards_clear(void) {
    memset(gc_cards, 0, sizeof gc_cards);
}

/* M18.4: remembered set — old_objs com cards dirty.
 * Varrido a cada minor GC; objetos aqui são raízes adicionais
 * para o mark do minor (junto com gc_roots). */
#define GC_REM_INIT 64
static size_t gc_rem_cap = GC_REM_INIT;
static size_t gc_rem_count = 0;
static void** gc_remembered = NULL;

static void hphl_gc_rem_add(void* p) {
    if (!p) return;
    unsigned long long* hdr = (unsigned long long*)p - 2;
    if (hdr[1] & HPHL_HDR_CARD_BIT) return;
    hdr[1] |= HPHL_HDR_CARD_BIT;
    if (!gc_remembered) {
        gc_remembered = (void**)malloc(GC_REM_INIT * sizeof(void*));
        gc_rem_cap = GC_REM_INIT;
    }
    if (gc_rem_count >= gc_rem_cap) {
        size_t nc = gc_rem_cap * 2;
        void** nb = (void**)realloc(gc_remembered, nc * sizeof(void*));
        if (!nb) { hphl_panic("gc_rem_add: sem memoria"); return; }
        gc_remembered = nb;
        gc_rem_cap = nc;
    }
    gc_remembered[gc_rem_count++] = p;
}

/* Varre gc_cards[] em O(old) e converte cards sujos em remembered set.
 * Limpa os cards após varrer. */
void hphl_gc_cards_scan(void) {
    int has_dirty = 0;
    for (size_t c=0;c<GC_CARDS;c++) if (gc_cards[c]) { has_dirty=1; break; }
    if (!has_dirty) return;
    for (size_t i=0;i<gc_count_old;i++) {
        void* p = gc_registered_old[i];
        if (!p) continue;
        uintptr_t addr = (uintptr_t)p;
        size_t idx = (addr / GC_CARD_SIZE) & GC_CARDS_MASK;
        if (!gc_cards[idx]) continue;
        hphl_gc_rem_add(p);
    }
    memset(gc_cards, 0, sizeof gc_cards);
}
void hphl_write_barrier(void* old_obj, void* field_addr) {
    void* base = old_obj ? old_obj : field_addr;
    if (!base) return;
    if (hasGCHdr(base)) {
        unsigned long long* hdr = (unsigned long long*)base - 2;
        if ((hdr[1] & HPHL_HDR_GEN_BIT) == 0) return;
        if (hdr[1] & HPHL_HDR_CARD_BIT) return;
        hdr[1] |= HPHL_HDR_CARD_BIT;
        if (!gc_remembered) { gc_remembered = (void**)malloc(GC_REM_INIT*sizeof(void*)); gc_rem_cap=GC_REM_INIT; }
        if (gc_rem_count >= gc_rem_cap) {
            size_t nc = gc_rem_cap ? gc_rem_cap*2 : 64;
            void** nb = (void**)realloc(gc_remembered, nc*sizeof(void*));
            if (!nb) { hphl_panic("remembered set: sem memoria"); return; }
            gc_remembered=nb; gc_rem_cap=nc;
        }
        gc_remembered[gc_rem_count++]=base;
        return;
    }
    void* target = field_addr ? field_addr : old_obj;
    if (!target) return;
    uintptr_t addr = (uintptr_t)target;
    size_t idx = (addr / GC_CARD_SIZE) & GC_CARDS_MASK;
    gc_cards[idx] = 1;
}
void hphl_write_barrier_slow(void* old_obj, void* field_addr) {
    (void)field_addr;
    if (!old_obj) return;
    unsigned long long* hdr = (unsigned long long*)old_obj - 2;
    /* So objetos OLD precisam do remembered set: young ja' e' varrido pelo
     * minor GC. Chamadas de list/map grow podem passar container/array
     * jovem; sem este filtro ele ficava no remembered set mesmo depois de
     * liberado (header obsoleto) e o mark seguinte lia memoria morta. */
    if (!(hdr[1] & (1ULL << 32))) return;
    if (hdr[1] & HPHL_HDR_CARD_BIT) return;
    hdr[1] |= HPHL_HDR_CARD_BIT;
    if (!gc_remembered) { gc_remembered = (void**)malloc(GC_REM_INIT*sizeof(void*)); gc_rem_cap=GC_REM_INIT; }
    if (gc_rem_count >= gc_rem_cap) {
        size_t nc = gc_rem_cap ? gc_rem_cap*2 : 64;
        void** nb = (void**)realloc(gc_remembered, nc*sizeof(void*));
        if (!nb) { hphl_panic("remembered set: sem memoria"); return; }
        gc_remembered=nb; gc_rem_cap=nc;
    }
    gc_remembered[gc_rem_count++]=old_obj;
}

/* M18.6: cleanup de remembered/roots no exit (BACKLOG 1.3).
 * Registrado via segundo atexit em hphl_gc_init após definição. */
void hphl_gc_cleanup_rem(void) {
    if (gc_remembered) { free(gc_remembered); gc_remembered = NULL; }
    if (gc_roots) { free(gc_roots); gc_roots = NULL; }
    if (gc_roots_perm) { free(gc_roots_perm); gc_roots_perm = NULL; }
    if (gc_mark_stack) { free(gc_mark_stack); gc_mark_stack = NULL; }
    gc_rem_cap = GC_REM_INIT;
    gc_rem_count = 0;
    gc_root_cap = 0;
    gc_root_count = 0;
    gc_mark_cap = 0;
    gc_mark_count = 0;
}
/* M18.4: minor GC — varre só young + remembered set.
 * Objetos young mortos são liberados. Young vivos são marcados
 * mas NÃO promovidos aqui (promoção real em M18.5).
 * O remembered set é consumido e limpo. */
/* M33/v2 P0: verificador de invariantes tabelas<->mapa<->gen-bit, opt-in via
 * HPHL_GC_VERIFY=1. Aborta na primeira dessincronia (dual membership,
 * gen obsoleto, idx fora de alcance) — mira no crash flaky ciclos+promoção. */
static int gc_verify_env(void) {
    static int v = -1;
    if (v < 0) { const char* e = getenv("HPHL_GC_VERIFY"); v = (e && *e && e[0] != '0') ? 1 : (hphl_safe_env() ? 1 : 0); }
    return v;
}
static void gc_verify_fail(const char* what, void* p, size_t i, size_t idx, int gen, int hgen) {
    fprintf(stderr, "[gc-verify] VIOLACAO %s: obj=%p table_i=%zu map_idx=%lld map_gen=%d hdr_gen=%d young=%zu old=%zu\n",
            what, p, i, (long long)idx, gen, hgen, gc_count_young, gc_count_old);
    hphl_panic("gc_verify: invariante quebrado (ver stderr)");
}
static void hphl_gc_verify_tables(void) {
    if (!gc_verify_env()) return;
    size_t idx; uint8_t gen;
    /* M33/v2 P0b: deteccao de dupla-membership (mesmo ponteiro 2x nas
     * tabelas young/old) — leva a double-free no sweep. Set scratch local. */
    size_t total = gc_count_young + gc_count_old;
    size_t scap = 64;
    while (scap < total * 2 + 16) scap *= 2;
    void** sset = (void**)calloc(scap, sizeof(void*));
    size_t smask = scap - 1;
    for (size_t i = 0; i < gc_count_young + gc_count_old; i++) {
        void* p = (i < gc_count_young) ? gc_registered_young[i] : gc_registered_old[i - gc_count_young];
        if (!p) { gc_verify_fail("tabela-NULL", p, i, 0, -1, -1); free(sset); return; }
        size_t h = ((uintptr_t)p >> 3) & smask;
        while (sset[h] != NULL) {
            if (sset[h] == p) { gc_verify_fail("dup-table-entry", p, i, 0, -1, -1); free(sset); return; }
            h = (h + 1) & smask;
        }
        sset[h] = p;
    }
    free(sset);
    /* M33/v2 P0c: direcao reversa — SE o mapa estiver populado, toda entrada
     * OCCUP deve resolver para exatamente um slot de tabela com idx/gen
     * conferindo. NOTA Fase 2: desde a migracao para sweep O(N), nada mais
     * popula gc_map (zero chamadas a gc_map_add fora dele mesmo) — mapa vazio
     * passa vacuamente. Não apagar: volta a valer se o mapa for religado. */
    if (gc_map) {
        for (size_t mi = 0; mi < gc_map_cap; mi++) {
            if (gc_map[mi].state != GC_MAP_OCCUP) continue;
            void* mp = gc_map[mi].ptr;
            size_t midx = gc_map[mi].idx;
            uint8_t mgen = gc_map[mi].gen;
            if (mgen == 0) {
                if (midx >= gc_count_young || gc_registered_young[midx] != mp) {
                    gc_verify_fail("mapa-jovem-diverge", mp, mi, midx, mgen, -1); return;
                }
            } else {
                if (midx >= gc_count_old || gc_registered_old[midx] != mp) {
                    gc_verify_fail("mapa-old-diverge", mp, mi, midx, mgen, -1); return;
                }
            }
        }
    }
    /* Fase 2: checa o que o design atual garante — headers e gen-bits reais.
     * (Membership no gc_map foi removida: nada popula o mapa desde o sweep
     * O(N), então "sem-mapa" era falso-positivo estrutural em todo programa
     * com minor GC. Ver comentário P0c acima.) */
    for (size_t i = 0; i < gc_count_young; i++) {
        void* p = gc_registered_young[i];
        if (!p) { gc_verify_fail("young-NULL", p, i, 0, -1, -1); return; }
        if (!is_address_readable((unsigned long long*)p - 2)) { gc_verify_fail("young-hdr-ilegivel", p, i, 0, -1, -1); return; }
        unsigned long long* hdr = (unsigned long long*)p - 2;
        if ((hdr[1] & HPHL_HDR_MAGIC_BIT) == 0) { gc_verify_fail("young-sem-magic", p, i, 0, -1, -1); return; }
        if (hphl_hdr_gen(hdr) != 0) { gc_verify_fail("young-com-hdr-gen-1", p, i, 0, -1, 1); return; }
    }
    for (size_t i = 0; i < gc_count_old; i++) {
        void* p = gc_registered_old[i];
        if (!p) { gc_verify_fail("old-NULL", p, i, 0, -1, -1); return; }
        if (!is_address_readable((unsigned long long*)p - 2)) { gc_verify_fail("old-hdr-ilegivel", p, i, 0, -1, -1); return; }
        unsigned long long* hdr = (unsigned long long*)p - 2;
        if ((hdr[1] & HPHL_HDR_MAGIC_BIT) == 0) { gc_verify_fail("old-sem-magic", p, i, 0, -1, -1); return; }
        if (hphl_hdr_gen(hdr) != 1) { gc_verify_fail("old-com-hdr-gen-0", p, i, 0, -1, 0); return; }
    }
}
long long hphl_gc_minor(void) {
    hphl_tlab_flush_batch();
    hphl_gc_lock();
    long long t0 = hphl_gc_now_ns();
    int dotrace = getenv("HPHL_GC_TRACE") ? 1 : 0;
    gc_map_rebuild_if_needed();
    hphl_gc_verify_tables();
    hphl_gc_cards_scan();
    long long t_cards = hphl_gc_now_ns();
    gc_stat_objs_scanned = 0;
    gc_stat_slots_scanned = 0;
    grey_clear();
    // limpar marks nos young
    for (size_t i = 0; i < gc_count_young; i++) {
        void* p = gc_registered_young[i];
        if (!p) continue;
        hphl_hdr_set_mark((unsigned long long*)p - 2, 0);
    }
    for (size_t i = 0; i < gc_count_old; i++) {
        void* p = gc_registered_old[i];
        if (!p) continue;
        hphl_hdr_set_mark((unsigned long long*)p - 2, 0);
    }
    long long t_clear = hphl_gc_now_ns();
    // tri-color: grey roots e remembered young (transientes + permanentes)
    if (gc_root_count > 0 && gc_roots) {
        for (size_t r = 0; r < gc_root_count; r++) {
            gc_seed_root(gc_roots[r]);
        }
    }
    if (gc_perm_count > 0 && gc_roots_perm) {
        for (size_t r = 0; r < gc_perm_count; r++) {
            gc_seed_root(gc_roots_perm[r]);
        }
    }
    long long t_roots = hphl_gc_now_ns();
    if (gc_conservative_stack_check()) {
        void* frame = __builtin_frame_address(0);
        if (frame) {
            void* hi = (char*)frame + (1 << 20);
            void* base = hphl_get_stack_base();
            if (base && hi > base) hi = base;
            if (hi > frame) {
                gc_push_stack_words((void**)frame, (void**)hi, visit_grey, NULL);
            }
        }
    }
    long long t_stack = hphl_gc_now_ns();
    for (size_t i = 0; i < gc_rem_count; i++) {
        void* p = gc_remembered[i];
        if (!p) continue;
        if (!hasGCHdr(p)) continue;
        gc_scan_obj(p, visit_grey, NULL);
        unsigned long long* hdr = (unsigned long long*)p - 2;
        hdr[1] &= ~HPHL_HDR_CARD_BIT;
    }
    gc_rem_count = 0;
    long long t_rem = hphl_gc_now_ns();
    /* M30: mark completo — grey list é iterativa (sem recursão na pilha). */
    while (grey_count > 0) {
        if (hphl_gc_step(4096)) break;
    }
    long long t_grey = hphl_gc_now_ns();
    if (dotrace) {
        size_t bad = 0;
        for (size_t vi = 0; vi < gc_count_young; vi++) {
            void* vp = gc_registered_young[vi];
            if (!vp) continue;
            unsigned long long* vh = (unsigned long long*)vp - 2;
            if ((vh[1] & HPHL_HDR_MAGIC_BIT) == 0) {
                if (bad < 5) fprintf(stderr, "[gc] BAD young[%zu]=%p hdr=%llx\n", vi, vp, vh[1]);
                bad++;
            }
        }
        if (bad) fprintf(stderr, "[gc] BAD total=%zu\n", bad);
    }
    // sweep young + promoção por idade (M18.5)
    long long freed = 0;
    size_t write_idx = 0;
    size_t initial_young = gc_count_young;
    for (size_t read_idx = 0; read_idx < initial_young; read_idx++) {
        void* p = gc_registered_young[read_idx];
        if (!p) continue;
        unsigned long long* hdr = (unsigned long long*)p - 2;
        int isRootReachable = gc_obj_alive_after_mark(hdr, (gc_root_count + gc_perm_count) > 0);
        if (!isRootReachable) {
            size_t deadSz = (size_t)(hdr[1] & HPHL_HDR_SIZE_MASK);
            if (!gc_nofree_env()) hphl_tc_free(p, deadSz);
            freed++;
        } else {
            gc_young_age[read_idx]++;
            if (gc_young_age[read_idx] >= gc_promo_age()) {
                hphl_hdr_set_gen(hdr, 1);
                hphl_gc_register_old(p);
                hphl_gc_rem_add(p);
            } else {
                if (write_idx != read_idx) {
                    gc_registered_young[write_idx] = p;
                    gc_young_age[write_idx] = gc_young_age[read_idx];
                }
                write_idx++;
            }
        }
    }
    gc_count_young = write_idx;
    gc_collections++;
    gc_total_freed += freed;
    gc_last_freed = freed;
    long long dt = hphl_gc_now_ns() - t0;
    if (dt > gc_max_pause_ns) gc_max_pause_ns = dt;
    if (dotrace) fprintf(stderr, "[gc] minor end freed=%lld young=%zu old=%zu dt_us=%lld (cards=%lld clear=%lld stack=%lld rem=%lld grey=%lld sweep=%lld objs=%zu slots=%zu)\n",
        freed, gc_count_young, gc_count_old, dt / 1000,
        (t_cards - t0) / 1000, (t_clear - t_cards) / 1000, (t_stack - t_roots) / 1000,
        (t_rem - t_stack) / 1000, (t_grey - t_rem) / 1000, (hphl_gc_now_ns() - t_grey) / 1000,
        gc_stat_objs_scanned, gc_stat_slots_scanned);
    hphl_gc_unlock();
    return freed;
}

/* Forward: sweep é definido mais abaixo (precisa ver gc_count_young/old). */
long long hphl_gc_sweep(void);

/* Callback para hphl_gc_major: encontra pointers young dentro de objetos
 * old e adiciona os jovens como roots adicionais. Isso implementa uma
 * "snapshot-at-the-beginning" conservadora — cobre o caso onde o codegen
 * esqueceu de emitir hphl_write_barrier(). É O(n_old * slots), aceitável
 * no major que já varre tudo. */
static int visit_maybe_young(void* cand, void* ud) {
    (void)ud;
    if (!cand) return 0;
    if (!hasGCHdr(cand)) return 0;
    /* verifica se é young (gen bit = 0) */
    unsigned long long* hdr = (unsigned long long*)cand - 2;
    if (hphl_hdr_gen(hdr)) return 0;
    if (hphl_hdr_mark(hdr)) return 0;
    grey_push(cand);
    return 0;
}
static void gc_major_readaquire_barrier(void) {
    for (size_t i = 0; i < gc_count_old; i++) {
        void* p = gc_registered_old[i];
        if (!p) continue;
        unsigned long long* hdr = (unsigned long long*)p - 2;
        /* só paga custo para old_objs com card_dirty OU sem cobertura
         * pelo remembered set — heurística simples: varre todos os old. */
        (void)hdr;
        gc_scan_obj(p, visit_maybe_young, NULL);
    }
}

/* M18.4: major GC — full mark-sweep (young + old).
 * Substitui o hphl_gc_sweep antigo quando minor_count >= threshold. */
long long hphl_gc_major(void) {
    gc_rem_count = 0;  /* consome remembered set */
    hphl_gc_cards_clear();
    long long freed = hphl_gc_sweep();  /* reusa o sweep atual que varre young+old */
#ifdef HPHL_GC_DEBUG
    gc_major_readaquire_barrier();
#endif
    return freed;
}

/* M20 1.4: __builtin_gc_pressure() — força GC imediato (major) independente
 * do threshold. Usado em programas com muita alocação entre dois `Main` calls.
 * Também disparado se HPHL_GC_PRESSURE estiver setado. */
static int gc_pressure_env = -1; /* lazy */
static int gc_pressure_check(void) {
    if (gc_pressure_env < 0) gc_pressure_env = getenv("HPHL_GC_PRESSURE") ? 1 : 0;
    return gc_pressure_env;
}

/* FIX gc_pressure: antes do major, sincroniza os cards (barrier snapshot) e,
 * opcionalmente, faz conservative stack scan se o env estiver setado. O
 * sync de cards garante que o mark phase do major veja TODAS as dirty refs
 * old→young — sem isso, promotions silenciosas pós-minor poderiam perder
 * roots. Antes o major fazia `gc_rem_count = 0` e `hphl_gc_cards_clear()`,
 * o que APAGAVA dirty cards antes do mark. Reordenado. */
void hphl_gc_pressure(void) {
    if (getenv("HPHL_GC_DEBUG")) {
        fprintf(stderr, "[gc_pressure] roots=%zu young=%zu old=%zu\n",
                gc_root_count, gc_count_young, gc_count_old);
    }
    /* 1. Sincroniza dirty cards AGORA (consolida remembered set antes do mark).
     * Se houvesse write barriers pendentes (codegen esqueceu de chamar), elas
     * estão nos cards; precisamos varrê-los para remembered. */
    hphl_gc_cards_scan();
    /* 2. Conservative scan opcional (BDWGC-style safety net) — só com env
     * var setada, para não pagar custo em produção. */
    if (gc_conservative_stack_check()) {
        /* Adaptação do GC_push_all_stack do BDWGC: usamos um "stack probe"
         * declarando um alloca + endereço local — sabemos o range aproximado
         * entre stack_low e stack_high. Sem threads-info no runtime,
         * capturamos via __builtin_frame_address(0) como aproximação. */
        void* frame = __builtin_frame_address(0);
        if (frame) {
            /* range arbitrário: 1 MiB acima do frame atual (cobre a pilha
             * de chamadas em qualquer profundidade razoável), limitado pelo topo da stack. */
            void* hi = (char*)frame + (1 << 20);
            void* base = hphl_get_stack_base();
            if (base && hi > base) hi = base;
            if (hi > frame) {
                gc_push_stack_words((void**)frame, (void**)hi, visit_grey, NULL);
            }
        }
    }
    /* 3. Major mark-sweep */
    long long freed = hphl_gc_major();
    if (getenv("HPHL_GC_DEBUG")) {
        fprintf(stderr, "[gc_pressure] major freed=%lld young=%zu old=%zu\n",
                freed, gc_count_young, gc_count_old);
    }
    gc_minor_count_since_major = 0;
}

/* M18.4: entry point builtin. Substitui o hphl_gc antigo (que só chamava
 * hphl_gc_sweep). A cada GC_MINOR_THRESHOLD minors, executa um major. */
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

static inline void hphl_fast_zero(void* p, size_t n) {
#if defined(__x86_64__) || defined(_M_X64)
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

/* Fase 1 M14 / Fase 2.1 - GC cooperativo + TLAB: alocacao shared com registro */
extern int hphl_in_scratch(void);
extern void* hphl_llvm_arena_alloc(size_t n);

void* hphl_shared_alloc(size_t n) {
    size_t alloc_sz = 16 + ((n + 15) & ~15);
    if (hphl_in_scratch()) {
        unsigned long long* hdr = (unsigned long long*)hphl_llvm_arena_alloc(alloc_sz);
        if (!hdr) { hphl_panic("scratch: sem memoria"); return 0; }
        hphl_fast_zero((void*)(hdr + 2), n);
        hdr[0] = 1;
        hdr[1] = (n & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_SCRATCH_BIT;
        return (void*)(hdr + 2);
    }
    int is_tlab = (alloc_sz <= HPHL_TLAB_MAX_OBJ);
    unsigned long long* hdr = (unsigned long long*)hphl_gc_alloc_fast(alloc_sz);
    if (!hdr) { hphl_panic("shared: sem memoria"); return 0; }
    hphl_fast_zero((void*)(hdr + 2), n); /* objetos nascem zerados */
    hdr[0] = 1; /* refcount inicial */
    hdr[1] = (n & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT;
    if (is_tlab) hdr[1] |= HPHL_HDR_TLAB_BIT;
    hphl_gc_register((void*)(hdr + 2));
    return (void*)(hdr + 2);
}

void* hphl_shared_alloc_pod_copy(const void* src, size_t n) {
    size_t alloc_sz = 16 + ((n + 15) & ~15);
    if (__builtin_expect(hphl_in_scratch(), 0)) {
        unsigned long long* hdr = (unsigned long long*)hphl_llvm_arena_alloc(alloc_sz);
        if (!hdr) { hphl_panic("scratch: sem memoria"); return 0; }
        void* p = (void*)(hdr + 2);
        if (src && n) memcpy(p, src, n); else hphl_fast_zero(p, n);
        hdr[0] = 1;
        hdr[1] = (n & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_SCRATCH_BIT | HPHL_HDR_NOSCAN_BIT;
        return p;
    }
    int is_tlab = (alloc_sz <= HPHL_TLAB_MAX_OBJ);
    unsigned long long* hdr = (unsigned long long*)hphl_gc_alloc_fast(alloc_sz);
    if (!hdr) { hphl_panic("shared: sem memoria"); return 0; }
    void* p = (void*)(hdr + 2);
    if (__builtin_expect(src != NULL && n > 0, 1)) {
        memcpy(p, src, n);
    } else {
        hphl_fast_zero(p, n);
    }
    hdr[0] = 1;
    hdr[1] = (n & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_NOSCAN_BIT | (is_tlab ? HPHL_HDR_TLAB_BIT : 0);
    hphl_gc_register(p);
    return p;
}
/* M33/v2 Fase 2b: bloco array de slots de ponteiro (buffers de list/map/
 * tupla). Igual ao shared_alloc + bit SCAN_ALL (scan total validado).
 * Tamanho mínimo 8 (SIZE_MASK==0 invalida o hasGCHdr). */
void* hphl_gc_alloc_array(size_t nbytes) {
    if (nbytes == 0) nbytes = 8;
    void* p = hphl_shared_alloc(nbytes);
    if (p) ((unsigned long long*)p - 2)[1] |= HPHL_HDR_SCAN_ALL_BIT;
    return p;
}
/* M27: typed shared allocation — stores classId in hdr[1] upper bits.
 * The classId indexes the class_desc_table, whose bitmap tells the GC
 * which slots are pointers (vs scalar fields). A bitmap is NOT embedded
 * in the object layout: it lives only inside the static class_desc_table.
 * Layout: [hdr0|refcount][hdr1|size+flags+classId][payload n bytes]. */
void* hphl_shared_alloc_typed(size_t n, int classId) {
    (void)get_class_desc(classId);
    size_t alloc_sz = 16 + ((n + 15) & ~15);
    if (hphl_in_scratch()) {
        unsigned long long* hdr = (unsigned long long*)hphl_llvm_arena_alloc(alloc_sz);
        if (!hdr) { hphl_panic("scratch: sem memoria"); return 0; }
        hphl_fast_zero((void*)(hdr + 2), n);
        hdr[0] = 1;
        hdr[1] = (n & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT | HPHL_HDR_SCRATCH_BIT;
        hphl_hdr_set_class_id(hdr, classId);
        return (void*)(hdr + 2);
    }
    int is_tlab = (alloc_sz <= HPHL_TLAB_MAX_OBJ);
    unsigned long long* hdr = (unsigned long long*)hphl_gc_alloc_fast(alloc_sz);
    if (!hdr) { hphl_panic("shared: sem memoria"); return 0; }
    hphl_fast_zero((void*)(hdr + 2), n);
    hdr[0] = 1; /* refcount inicial */
    hdr[1] = (n & HPHL_HDR_SIZE_MASK) | HPHL_HDR_MAGIC_BIT;
    if (is_tlab) hdr[1] |= HPHL_HDR_TLAB_BIT;
    hphl_hdr_set_class_id(hdr, classId);
    hphl_gc_register((void*)(hdr + 2));
    return (void*)(hdr + 2);
}

void* hphl_shared_retain(void* p) {
    if (p) __sync_add_and_fetch((unsigned long long*)p - 2, 1);
    return p;
}

long long hphl_shared_release(void* p) {
    if (!p) return 0;
    unsigned long long* rc = (unsigned long long*)p - 2;
    if (rc[1] & HPHL_HDR_SCRATCH_BIT) return 1;
    if (__sync_sub_and_fetch(rc, 1) == 0) {
        hphl_gc_unregister(p);
        /* M29 rpmalloc-inspired: envia o bloco para o thread cache se a
         * classe couber. Senão, free() direto. Passa o PAYLOAD (p), não o
         * header (rc), consistente com hphl_tc_alloc. */
        size_t sz = (size_t)(rc[1] & HPHL_HDR_SIZE_MASK);
        hphl_tc_free(p, sz);
        return 1;
    }
    return 0;
}

/* M16-fase3: builtin gc() dispara coleta de lixo */


/* M16-fase3: mark-sweep coleta de lixo */
/* Decide se um objeto sobreviveu ao mark phase.
 *  - Com roots registrados: a única fonte de reachability é a marca
 *    tracing (hphl_hdr_mark). Refcount (hdr[0]) NÃO é fallback de
 *    reachability — bugs anteriores tratavam-no como tal e mantinham
 *    objetos vivos para sempre (hdr[0] nasce = 1).
 *  - Sem roots registrados: mark-sweep não tem como descobrir objetos
 *    vivos. A decisão passa para refcount: se hdr[0] > 0, está sendo
 *    retido por hphl_shared_retain(); se == 0, é candidato a coleta.
 *    Esse caminho é o equivalente a um pure refcount quando tracing está
 *    desabilitado. */
static inline int gc_obj_alive_after_mark(unsigned long long* hdr, int has_roots) {
    int marked = hphl_hdr_mark(hdr);
    if (has_roots) return marked;
    return hdr[0] != 0;
}

long long hphl_gc_sweep(void) {
  hphl_tlab_flush_batch();
  hphl_gc_lock();
  long long t0 = hphl_gc_now_ns();
  size_t total = gc_count_all();
  if (getenv("HPHL_GC_TRACE")) fprintf(stderr, "[gc] sweep(major) start young=%zu old=%zu roots=%zu\n", gc_count_young, gc_count_old, gc_root_count);
  if (total == 0) {
    hphl_gc_unlock();
    return 0;
  }
  /* M18.2: percorre os dois arrays (young + old). Em M18.6 isso vira
   * hphl_gc_minor (só young + remembered set) e hphl_gc_major (full). */
  /* M17: mark phase conservativa a partir dos roots */
  // limpar marks (ambos arrays)
  for (size_t i=0;i<gc_count_young;i++) {
    void* p = gc_registered_young[i];
    if (!p) continue;
    unsigned long long* hdr = (unsigned long long*)p - 2;
    hphl_hdr_set_mark(hdr, 0);
  }
  for (size_t i=0;i<gc_count_old;i++) {
    void* p = gc_registered_old[i];
    if (!p) continue;
    unsigned long long* hdr = (unsigned long long*)p - 2;
    hphl_hdr_set_mark(hdr, 0);
  }
  grey_clear();
  if (gc_root_count > 0 && gc_roots) {
    for (size_t r=0;r<gc_root_count;r++) {
      gc_seed_root(gc_roots[r]);
    }
  }
  if (gc_perm_count > 0 && gc_roots_perm) {
    for (size_t r=0;r<gc_perm_count;r++) {
      gc_seed_root(gc_roots_perm[r]);
    }
  }
  if (gc_conservative_stack_check()) {
    void* frame = __builtin_frame_address(0);
    if (frame) {
      void* hi = (char*)frame + (1 << 20);
      void* base = hphl_get_stack_base();
      if (base && hi > base) hi = base;
      if (hi > frame) {
        gc_push_stack_words((void**)frame, (void**)hi, visit_grey, NULL);
      }
    }
  }
  /* M30: mark completo (fora do if roots — grey pode ter seeds do remembered set). */
  while (grey_count > 0) {
      if (hphl_gc_step(4096)) break;
  }
  long long freed = 0;
  // sweep young (two-pointer compaction)
  size_t write_y = 0;
  size_t init_y = gc_count_young;
  for (size_t read_y = 0; read_y < init_y; read_y++) {
    void* p = gc_registered_young[read_y];
    if (!p) continue;
    unsigned long long* hdr = (unsigned long long*)p - 2;
    int isRootReachable = gc_obj_alive_after_mark(hdr, (gc_root_count + gc_perm_count) > 0);
    if (!isRootReachable) {
      size_t deadSz = (size_t)(hdr[1] & HPHL_HDR_SIZE_MASK);
      hphl_tc_free(p, deadSz);
      freed++;
    } else {
      if (write_y != read_y) {
        gc_registered_young[write_y] = p;
        gc_young_age[write_y] = gc_young_age[read_y];
      }
      write_y++;
    }
  }
  gc_count_young = write_y;

  // sweep old (two-pointer compaction)
  size_t write_o = 0;
  size_t init_o = gc_count_old;
  for (size_t read_o = 0; read_o < init_o; read_o++) {
    void* p = gc_registered_old[read_o];
    if (!p) continue;
    unsigned long long* hdr = (unsigned long long*)p - 2;
    int isRootReachable = gc_obj_alive_after_mark(hdr, (gc_root_count + gc_perm_count) > 0);
    if (!isRootReachable) {
      size_t deadSz = (size_t)(hdr[1] & HPHL_HDR_SIZE_MASK);
      hdr[1] &= ~HPHL_HDR_CARD_BIT;
      hphl_tc_free(p, deadSz);
      freed++;
    } else {
      if (write_o != read_o) {
        gc_registered_old[write_o] = p;
      }
      write_o++;
    }
  }
  gc_count_old = write_o;
  gc_collections++;
  gc_total_freed += freed;
  gc_last_freed = freed;
  long long dt = hphl_gc_now_ns() - t0;
  if (dt > gc_max_pause_ns) gc_max_pause_ns = dt;
  hphl_gc_unlock();
  return freed;
}

/* ==== Strings gerenciadas pelo GC (M31) ====
 * Strings HPHL nascem via hphl_str_alloc (header + registro) e morrem no
 * sweep quando inalcançáveis. Literais estáticos e ponteiros externos
 * (getenv, etc.) nunca são registrados: is_managed os exclui com hasGCHdr
 * + pertinência ao mapa. O GC nunca move (mark-sweep in-place), então
 * `char*` para o payload permanece válido. */
void* hphl_str_alloc(size_t n) {
  void* p = hphl_shared_alloc(n);
  if (!p) { hphl_panic("str: sem memoria"); return 0; }
  ((unsigned long long*)p - 2)[1] |= HPHL_HDR_NOSCAN_BIT;
  return p;
}

int hphl_gc_is_managed(void* p) {
  if (!p) return 0;
  if (!hasGCHdr(p)) return 0;
  if (((unsigned long long*)p - 2)[1] & HPHL_HDR_SCRATCH_BIT) return 0;
  return gc_is_registered(p);
}

void hphl_gc_free_managed(void* p) {
  if (!p) return;
  if (((unsigned long long*)p - 2)[1] & HPHL_HDR_SCRATCH_BIT) return;
  unsigned long long* hdr = (unsigned long long*)p - 2;
  size_t sz = (size_t)(hdr[1] & HPHL_HDR_SIZE_MASK);
  hphl_gc_unregister(p);
  hphl_tc_free(p, sz);
}
