/* -------------------------------------------------------------------------
 * list<T> dinâmico (Milestone 2)
 * ------------------------------------------------------------------------- */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
/* M33/v2 Fase 2b: containers participam do GC tracing (antes malloc cru →
 * elementos heap alcançáveis SÓ pelo buffer eram varridos prematuramente).
 * Header + buffers de ponteiros via blocos rastreados; occupied[] (bytes)
 * continua cru. Stores em buffer possivelmente old Hữu write barrier. */
extern void* hphl_shared_alloc(size_t n);
extern void* hphl_gc_alloc_array(size_t nbytes);
extern long long hphl_shared_release(void* p);
extern void hphl_write_barrier_slow(void* old_obj, void* field_addr);
extern int hphl_gc_is_managed(void* p);
void hphl_list_check(long long index, void* p);
typedef struct {
  long long count;
  long long capacity;
  void* items;
  long long elemSize;
} HphlList;

void* hphl_list_new_elem(long long elemSize) {
  HphlList* l = (HphlList*)hphl_shared_alloc(sizeof(HphlList));
  if (!l) {
    fprintf(stderr, "hphl: out of memory em list_new\n");
    exit(1);
  }
  if (elemSize <= 0) elemSize = 8;
  l->count = 0;
  l->capacity = 0;
  l->items = NULL;
  l->elemSize = elemSize;
  return l;
}

void* hphl_list_new(void) {
  return hphl_list_new_elem(8);
}

// B11: cria list com capacidade inicial n (evita realocações durante Add)
void* hphl_list_with_cap_elem(long long n, long long elemSize) {
  HphlList* l = (HphlList*)hphl_shared_alloc(sizeof(HphlList));
  if (!l) {
    fprintf(stderr, "hphl: out of memory em list_with_cap\n");
    exit(1);
  }
  if (elemSize <= 0) elemSize = 8;
  l->count = 0;
  l->capacity = n > 0 ? n : 0;
  l->elemSize = elemSize;
  l->items = NULL;
  if (l->capacity > 0) {
    l->items = hphl_gc_alloc_array((size_t)l->capacity * (size_t)elemSize);
    if (!l->items) {
      fprintf(stderr, "hphl: out of memory em list_with_cap items\n");
      exit(1);
    }
    ((unsigned long long*)l->items - 2)[1] |= (1ULL << 48); /* HPHL_HDR_NOSCAN_BIT ate receber ponteiro GC */
  }
  return l;
}

void* hphl_list_with_cap(long long n) {
  return hphl_list_with_cap_elem(n, 8);
}

void hphl_list_free(void* p) {
  HphlList* l = (HphlList*)p;
  if (!l) return;
  if (l->items) hphl_shared_release(l->items);
  hphl_shared_release(l);
}

static void hphl_list_grow(HphlList* l) {
  long long es = l->elemSize > 0 ? l->elemSize : 8;
  if (l->capacity > (long long)(SIZE_MAX / 2 / (size_t)es)) {
    fprintf(stderr, "hphl: list capacity overflow\n");
    exit(1);
  }
  long long nc = l->capacity ? l->capacity * 2 : 8;
  unsigned long long noscan = (1ULL << 48);
  if (l->items) {
    noscan = ((unsigned long long*)l->items - 2)[1] & (1ULL << 48);
  }
  /* Buffer rastreado novo + copia + libera o antigo (realloc direto
   * quebraria o registro GC). */
  void* ni = hphl_gc_alloc_array((size_t)nc * (size_t)es);
  if (!ni) {
    fprintf(stderr, "hphl: out of memory em list_add\n");
    exit(1);
  }
  ((unsigned long long*)ni - 2)[1] |= noscan;
  if (l->items) {
    memcpy(ni, l->items, (size_t)l->count * (size_t)es);
    hphl_shared_release(l->items);
  }
  l->items = ni;
  l->capacity = nc;
  /* Fix generational GC: o buffer novo e' young; se a lista ja' foi
   * promovida (old), o minor GC nao varre os campos dela sem card mark.
   * Sem esta barreira, o buffer era liberado e o Add seguinte escrevia
   * em memoria morta (crash intermitente ao montar listas de pastas). */
  hphl_write_barrier_slow(l, (void*)&l->items);
}

void hphl_list_add_i(void* p, long long v) {
  if (!p) return;
  HphlList* l = (HphlList*)p;
  if (l->count == l->capacity) hphl_list_grow(l);
  long long es = l->elemSize > 0 ? l->elemSize : 8;
  if (es == 1) {
    ((uint8_t*)l->items)[l->count++] = (uint8_t)v;
  } else if (es == 2) {
    ((uint16_t*)l->items)[l->count++] = (uint16_t)v;
  } else if (es == 4) {
    ((uint32_t*)l->items)[l->count++] = (uint32_t)v;
  } else {
    ((long long*)l->items)[l->count++] = v;
  }
  unsigned long long* item_hdr = (unsigned long long*)l->items - 2;
  if (__builtin_expect((item_hdr[1] & (1ULL << 48)) != 0, 1)) {
    if ((unsigned long long)v >= 0x10000ULL && ((unsigned long long)v & 7ULL) == 0 &&
        hphl_gc_is_managed((void*)(uintptr_t)v)) {
      item_hdr[1] &= ~(1ULL << 48);
    }
  }
  /* v pode ser ponteiro jovem num buffer promovido → barreira */
  if (__builtin_expect((item_hdr[1] & (1ULL << 32)) != 0, 0)) {
    hphl_write_barrier_slow(l->items, (char*)l->items + (l->count - 1) * es);
  }
  unsigned long long* hdr = (unsigned long long*)p - 2;
  if (__builtin_expect((hdr[1] & (1ULL << 32)) != 0, 0)) {
    hphl_write_barrier_slow(p, (char*)l->items + (l->count - 1) * es);
  }
}

void hphl_list_add_f(void* p, double v) {
  if (!p) return;
  HphlList* l = (HphlList*)p;
  if (l->count == l->capacity) hphl_list_grow(l);
  long long es = l->elemSize > 0 ? l->elemSize : 8;
  if (es == 4) {
    float f = (float)v;
    memcpy((char*)l->items + l->count * 4, &f, sizeof(float));
  } else {
    memcpy((char*)l->items + l->count * es, &v, sizeof(double));
  }
  l->count++;
}

/* Lista nula: sem esta guarda, l->count em p NULL é um ACCESS VIOLATION sem
   diagnóstico. Panic descritivo com arquivo:linha, no mesmo padrão do
   hphl_map_require (map nulo em map.Op()). */
static void hphl_list_require(void* p, const char* op) {
  if (p) return;
  char m[256];
  snprintf(m, sizeof m, "NullReferenceError: list nulo em list.%s()%s", op,
           hphl_err_where());
  fprintf(stderr, "hphl: panic: %s\n", m);
  hphl_dbg_exc_report(11, m);
  exit(1);
}

/* list.Pop(): remove e devolve o último elemento. Suporta listas monomórficas
   de 1, 2, 4 e 8 bytes sem lixo nos bits superiores. */
long long hphl_list_pop(void* p) {
  hphl_list_require(p, "Pop");
  HphlList* l = (HphlList*)p;
  if (l->count <= 0) hphl_list_check(-1, p);
  l->count--;
  long long es = l->elemSize > 0 ? l->elemSize : 8;
  if (es == 1) return (long long)((uint8_t*)l->items)[l->count];
  if (es == 2) return (long long)((uint16_t*)l->items)[l->count];
  if (es == 4) return (long long)((uint32_t*)l->items)[l->count];
  return ((long long*)l->items)[l->count];
}

char* hphl_join(void* listHandle, const char* sep) {
    HphlList* l = (HphlList*)listHandle;
    size_t lsep = strlen(sep);
    size_t total = 0;
    long long* items = (long long*)l->items;
    for (long long i = 0; i < l->count; i++)
        total += strlen((const char*)(intptr_t)items[i]) + lsep;
    if (total > 0) total -= lsep;
    char* out = (char*)hphl_str_alloc(total + 1);
    char* o = out;
    for (long long i = 0; i < l->count; i++) {
        const char* piece = (const char*)(intptr_t)items[i];
        size_t lp = strlen(piece);
        memcpy(o, piece, lp); o += lp;
        if (i < l->count - 1) { memcpy(o, sep, lsep); o += lsep; }
    }
    *o = 0;
    return out;
}
/* M27: writeLines - writes list<string> to file, one line per element */
int64_t hphl_write_lines(const char* path, void* listHandle) {
    FILE* f = fopen(path, "w");
    if (!f) return 0;
    HphlList* l = (HphlList*)listHandle;
    long long* items = (long long*)l->items;
    for (long long i = 0; i < l->count; i++) {
        const char* s = (const char*)(intptr_t)items[i];
        fprintf(f, "%s\n", s);
    }
    fclose(f);
    return 1;
}

long long hphl_list_len(void* p) { return ((HphlList*)p)->count; }

/* endereÃ§o do buffer de elementos (NULL se vazio) */
void* hphl_list_data(void* p) { return ((HphlList*)p)->items; }

/* fatia `[from, from+count)` do list como list novo (cÃ³pia de `..resto` no
   pattern). elemSize = tamanho em bytes de cada elemento (stride). */
void* hphl_list_slice(void* p, long long from, long long count, long long elemSize) {
  HphlList* src = (HphlList*)p;
  long long es = elemSize > 0 ? elemSize : (src && src->elemSize > 0 ? src->elemSize : 8);
  HphlList* out = (HphlList*)hphl_shared_alloc(sizeof(HphlList));
  if (!out) {
    fprintf(stderr, "hphl: out of memory em list_slice\n");
    exit(1);
  }
  out->count = count;
  out->capacity = count;
  out->elemSize = es;
  if (count == 0) {
    out->items = NULL;
  } else {
    out->items = hphl_gc_alloc_array((size_t)count * (size_t)es);
    if (!out->items) {
      fprintf(stderr, "hphl: out of memory em list_slice\n");
      exit(1);
    }
    if (src && src->items)
      memcpy(out->items, (const char*)src->items + from * es,
             (size_t)count * (size_t)es);
  }
  return out;
}

/* bounds check de indexação de list (tamanho dinâmico) */
void hphl_list_check(long long index, void* p) {
  long long len = ((HphlList*)p)->count;
  if (index < 0 || index >= len) {
    char m[256];
    snprintf(m, sizeof m, "Índice %lld fora dos limites do list (tamanho %lld)%s",
             index, len, hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(2, m);
    exit(1);
  }
}

/* Bounds check de array de tamanho constante. Sem isto, arr[i] fora do
   intervalo é um GEP em memória arbitrária: o processo morre com
   ACCESS VIOLATION e nenhum diagnóstico.
   (hphl_bounds_check em core.c faz o mesmo para o backend x64; os dois
   mensagens são mantidas idênticas para o programador ver o mesmo texto.) */
void hphl_array_check(long long index, long long len) {
  if (index < 0 || index >= len) {
    char m[256];
    snprintf(m, sizeof m, "Indice %lld fora dos limites do array (tamanho %lld)%s",
             index, len, hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_dbg_exc_report(3, m);
    exit(1);
  }
}

/* ===========================================================================
 * Fase 3.2: SwissTable map<K,V>
 * Tabela hash de alta performance inspirada na Abseil flat_hash_map (SwissTable).
 * - Array de controle de 1 byte por slot:
 *     0x80 = EMPTY
 *     0xFE = DELETED / TOMBSTONE
 *     0x00..0x7F = H2 (7 bits superiores do hash)
 * - Padding de 16 bytes sentinela espelhando os primeiros 16 slots, permitindo
 *   leituras SIMD de 16 bytes sem wrap-around ou bounds check no loop.
 * - Probing vetorizado SSE2 (_mm_loadu_si128, _mm_cmpeq_epi8, _mm_movemask_epi8)
 *   que inspeciona 16 slots em 1 instrução da CPU.
 * =========================================================================== */
#if defined(__x86_64__) || defined(__i386__)
#include <emmintrin.h>
#endif

#define HPHL_SWISS_EMPTY   ((char)0x80)
#define HPHL_SWISS_DELETED ((char)0xFE)
#define HPHL_SWISS_INITIAL_CAP 16

typedef struct {
  long long count;
  long long capacity;
  long long *keys;
  long long *vals;
  char *occupied; /* controle SwissTable: capacity + 16 bytes de espelho */
  int keyKind;    /* 0 int, 1 string, 2 bool, 3 char */
} HphlMap;

static inline unsigned char hphl_swiss_h2(unsigned long long hash) {
  return (unsigned char)((hash >> 57) & 0x7F);
}

static unsigned long long hphl_map_hash(long long key, int kind) {
  if (kind == 1) { // string: djb2 da conteÃºdo
    const char *s = (const char*)key;
    if (!s) return 0;
    unsigned long long h = 5381;
    for (const char *p=s; *p; p++) h = ((h<<5)+h) + (unsigned char)*p;
    return h;
  }
  // int/bool/char: valor direto
  return (unsigned long long)(key ^ (key>>33));
}

static int hphl_map_eq(long long a, long long b, int kind) {
  if (kind == 1) {
    const char *sa=(const char*)a, *sb=(const char*)b;
    if (sa==sb) return 1;
    if (!sa || !sb) return 0;
    return strcmp(sa,sb)==0;
  }
  return a==b;
}

static inline void hphl_swiss_set_ctrl(HphlMap* m, size_t idx, char val) {
  m->occupied[idx] = val;
  if (idx < 16) {
    m->occupied[m->capacity + idx] = val;
  }
}

void* hphl_map_new(long long keyKind) {
  HphlMap *m = (HphlMap*)hphl_shared_alloc(sizeof(HphlMap));
  if (!m) { fprintf(stderr, "hphl: out of memory em map_new\n"); exit(1); }
  long long cap = HPHL_SWISS_INITIAL_CAP;
  m->count = 0;
  m->capacity = cap;
  m->keys = (long long*)hphl_gc_alloc_array((size_t)cap * sizeof(long long));
  m->vals = (long long*)hphl_gc_alloc_array((size_t)cap * sizeof(long long));
  m->occupied = (char*)malloc((size_t)(cap + 16));
  m->keyKind = (int)keyKind;
  if (!m->keys || !m->vals || !m->occupied) { fprintf(stderr, "hphl: oom map\n"); exit(1); }
  memset(m->occupied, HPHL_SWISS_EMPTY, (size_t)(cap + 16));
  return m;
}

void hphl_map_free(void *p) {
  HphlMap *m = (HphlMap*)p;
  if (!m) return;
  if (m->keys) hphl_shared_release(m->keys);
  if (m->vals) hphl_shared_release(m->vals);
  free(m->occupied);
  hphl_shared_release(m);
}

static long long hphl_swiss_find(HphlMap* m, long long k, unsigned long long h) {
  unsigned char h2 = hphl_swiss_h2(h);
  size_t mask = (size_t)(m->capacity - 1);
  size_t idx = (size_t)h & mask;
  size_t step = 0;

  for (;;) {
#if defined(__x86_64__) || defined(__i386__)
    __m128i group = _mm_loadu_si128((__m128i const*)(m->occupied + idx));
    __m128i match = _mm_cmpeq_epi8(group, _mm_set1_epi8((char)h2));
    unsigned m_match = (unsigned)_mm_movemask_epi8(match);
    while (m_match != 0) {
      int bit = __builtin_ctz(m_match);
      size_t slot = (idx + (size_t)bit) & mask;
      if (hphl_map_eq(m->keys[slot], k, m->keyKind)) {
        return (long long)slot;
      }
      m_match &= (m_match - 1);
    }
    __m128i empty_match = _mm_cmpeq_epi8(group, _mm_set1_epi8(HPHL_SWISS_EMPTY));
    if (_mm_movemask_epi8(empty_match) != 0) {
      return -1;
    }
#else
    for (int b = 0; b < 16; b++) {
      size_t slot = (idx + (size_t)b) & mask;
      char c = m->occupied[slot];
      if ((unsigned char)c == h2 && hphl_map_eq(m->keys[slot], k, m->keyKind)) {
        return (long long)slot;
      }
      if (c == HPHL_SWISS_EMPTY) return -1;
    }
#endif
    step += 16;
    if (step >= (size_t)m->capacity) break;
    idx = (idx + step) & mask;
  }
  return -1;
}

static size_t hphl_swiss_find_free(HphlMap* m, unsigned long long h) {
  size_t mask = (size_t)(m->capacity - 1);
  size_t idx = (size_t)h & mask;
  size_t step = 0;

  for (;;) {
#if defined(__x86_64__) || defined(__i386__)
    __m128i group = _mm_loadu_si128((__m128i const*)(m->occupied + idx));
    __m128i is_empty = _mm_cmpeq_epi8(group, _mm_set1_epi8(HPHL_SWISS_EMPTY));
    __m128i is_deleted = _mm_cmpeq_epi8(group, _mm_set1_epi8(HPHL_SWISS_DELETED));
    __m128i match = _mm_or_si128(is_empty, is_deleted);
    unsigned m_free = (unsigned)_mm_movemask_epi8(match);
    if (m_free != 0) {
      int bit = __builtin_ctz(m_free);
      return (idx + (size_t)bit) & mask;
    }
#else
    for (int b = 0; b < 16; b++) {
      size_t slot = (idx + (size_t)b) & mask;
      char c = m->occupied[slot];
      if (c == HPHL_SWISS_EMPTY || c == HPHL_SWISS_DELETED) {
        return slot;
      }
    }
#endif
    step += 16;
    idx = (idx + step) & mask;
  }
}

static void hphl_map_grow(HphlMap *m) {
  long long old_cap = m->capacity;
  long long nc = old_cap * 2;
  long long *nk = (long long*)hphl_gc_alloc_array((size_t)nc * sizeof(long long));
  long long *nv = (long long*)hphl_gc_alloc_array((size_t)nc * sizeof(long long));
  char *no = (char*)malloc((size_t)(nc + 16));
  if (!nk || !nv || !no) { fprintf(stderr, "hphl: oom map grow\n"); exit(1); }
  memset(no, HPHL_SWISS_EMPTY, (size_t)(nc + 16));

  HphlMap new_m;
  new_m.capacity = nc;
  new_m.keys = nk;
  new_m.vals = nv;
  new_m.occupied = no;
  new_m.keyKind = m->keyKind;

  for (long long i = 0; i < old_cap; i++) {
    char c = m->occupied[i];
    if (c != HPHL_SWISS_EMPTY && c != HPHL_SWISS_DELETED) {
      unsigned long long h = hphl_map_hash(m->keys[i], m->keyKind);
      size_t slot = hphl_swiss_find_free(&new_m, h);
      new_m.keys[slot] = m->keys[i];
      new_m.vals[slot] = m->vals[i];
      hphl_swiss_set_ctrl(&new_m, slot, (char)hphl_swiss_h2(h));
    }
  }

  if (m->keys) hphl_shared_release(m->keys);
  if (m->vals) hphl_shared_release(m->vals);
  free(m->occupied);

  m->keys = nk;
  m->vals = nv;
  m->occupied = no;
  m->capacity = nc;

  hphl_write_barrier_slow(m, (void*)&m->keys);
}

static void hphl_map_require(void* p, const char* op) {
  if (p) return;
  char m[256];
  snprintf(m, sizeof m, "NullReferenceError: map nulo em map.%s()%s", op,
           hphl_err_where());
  fprintf(stderr, "hphl: panic: %s\n", m);
  hphl_dbg_exc_report(11, m);
  exit(1);
}

void hphl_map_put(void *p, long long k, long long v) {
  hphl_map_require(p, "Put");
  HphlMap *m = (HphlMap*)p;
  unsigned long long h = hphl_map_hash(k, m->keyKind);

  long long slot = hphl_swiss_find(m, k, h);
  if (slot >= 0) {
    m->vals[slot] = v;
    hphl_write_barrier_slow(m->vals, &m->vals[slot]);
    return;
  }

  if (m->count * 4 >= m->capacity * 3) {
    hphl_map_grow(m);
  }

  size_t free_slot = hphl_swiss_find_free(m, h);
  m->keys[free_slot] = k;
  m->vals[free_slot] = v;
  hphl_swiss_set_ctrl(m, free_slot, (char)hphl_swiss_h2(h));
  m->count++;

  hphl_write_barrier_slow(m->keys, &m->keys[free_slot]);
  hphl_write_barrier_slow(m->vals, &m->vals[free_slot]);
}

long long hphl_map_get(void *p, long long k) {
  hphl_map_require(p, "Get");
  HphlMap *m = (HphlMap*)p;
  unsigned long long h = hphl_map_hash(k, m->keyKind);
  long long slot = hphl_swiss_find(m, k, h);
  if (slot >= 0) return m->vals[slot];
  return 0;
}

long long hphl_map_contains(void *p, long long k) {
  hphl_map_require(p, "Contains");
  HphlMap *m = (HphlMap*)p;
  unsigned long long h = hphl_map_hash(k, m->keyKind);
  long long slot = hphl_swiss_find(m, k, h);
  return slot >= 0 ? 1 : 0;
}

long long hphl_map_remove(void *p, long long k) {
  hphl_map_require(p, "Remove");
  HphlMap *m = (HphlMap*)p;
  unsigned long long h = hphl_map_hash(k, m->keyKind);
  long long slot = hphl_swiss_find(m, k, h);
  if (slot >= 0) {
    hphl_swiss_set_ctrl(m, (size_t)slot, HPHL_SWISS_DELETED);
    m->count--;
    return 1;
  }
  return 0;
}

void hphl_map_clear(void *p) {
  hphl_map_require(p, "Clear");
  HphlMap *m = (HphlMap*)p;
  memset(m->occupied, HPHL_SWISS_EMPTY, (size_t)(m->capacity + 16));
  m->count = 0;
}

long long hphl_map_len(void *p) {
  hphl_map_require(p, "Length");
  return ((HphlMap*)p)->count;
}

/* tupla (M10.1b): bloco heap de NÃ—8 bytes; valor = handle (como classe).
 * AtribuiÃ§Ã£o entre variÃ¡veis clona (semÃ¢ntica de valor); elementos sÃ£o
 * lidos por destructuring. */
void *hphl_tuple_new(long long n) {
  void *p = hphl_gc_alloc_array((size_t)(n > 0 ? n : 1) * 8);
  if (!p) { fprintf(stderr, "hphl: out of memory em tuple_new\n"); exit(1); }
  return p;
}
void *hphl_tuple_clone(void *src, long long n) {
  if (!src) return NULL;
  void *p = hphl_gc_alloc_array((size_t)((n > 0 ? n : 1) * 8));
  if (!p) { fprintf(stderr, "hphl: out of memory em tuple_clone\n"); exit(1); }
  memcpy(p, src, (size_t)(n * 8));
  return p;
}

