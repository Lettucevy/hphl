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
  long long scan;
} HphlList;

void* hphl_list_new_elem(long long elemSize, long long scan) {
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
  l->scan = scan;
  return l;
}

void* hphl_list_new(void) {
  return hphl_list_new_elem(8, 1);
}

// B11: cria list com capacidade inicial n (evita realocações durante Add)
void* hphl_list_with_cap_elem(long long n, long long elemSize, long long scan) {
  HphlList* l = (HphlList*)hphl_shared_alloc(sizeof(HphlList));
  if (!l) {
    fprintf(stderr, "hphl: out of memory em list_with_cap\n");
    exit(1);
  }
  if (elemSize <= 0) elemSize = 8;
  l->count = 0;
  l->capacity = n > 0 ? n : 0;
  l->elemSize = elemSize;
  l->scan = scan;
  l->items = NULL;
  if (l->capacity > 0) {
    l->items = hphl_gc_alloc_array((size_t)l->capacity * (size_t)elemSize);
    if (!l->items) {
      fprintf(stderr, "hphl: out of memory em list_with_cap items\n");
      exit(1);
    }
    if (!scan) {
      HPHL_HDR_WORD(l->items) |= HPHL_HDR_NOSCAN_BIT; /* lista numerica */
    }
  }
  return l;
}

void* hphl_list_with_cap(long long n) {
  return hphl_list_with_cap_elem(n, 8, 1);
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
  /* Buffer rastreado novo + copia + libera o antigo (realloc direto
   * quebraria o registro GC). */
  void* ni = hphl_gc_alloc_array((size_t)nc * (size_t)es);
  if (!ni) {
    fprintf(stderr, "hphl: out of memory em list_add\n");
    exit(1);
  }
  if (!l->scan) {
    HPHL_HDR_WORD(ni) |= HPHL_HDR_NOSCAN_BIT;
  }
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
  if (l->scan) {
    /* v pode ser ponteiro jovem num buffer promovido → barreira */
    if (__builtin_expect((HPHL_HDR_WORD(l->items) & HPHL_HDR_GEN_BIT) != 0, 0)) {
      hphl_write_barrier_slow(l->items, (char*)l->items + (l->count - 1) * es);
    }
    if (__builtin_expect((HPHL_HDR_WORD(p) & HPHL_HDR_GEN_BIT) != 0, 0)) {
      hphl_write_barrier_slow(p, (char*)l->items + (l->count - 1) * es);
    }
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
  hphl_report_dbg_exc(11, m);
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

/* v2 RT-V2-004: slow-path exportado para fast-path inline de list<T>.Add() */
void hphl_list_grow_pub(void* p) {
  hphl_list_require(p, "Add");
  hphl_list_grow((HphlList*)p);
}

/* v2 RT-V2-004: Add/Pop contíguo por valor para list<PodStruct> (0 boxing, NOSCAN) */
void hphl_list_add_struct(void* p, const void* src) {
  hphl_list_require(p, "Add");
  HphlList* l = (HphlList*)p;
  if (l->count == l->capacity) hphl_list_grow(l);
  long long es = l->elemSize > 0 ? l->elemSize : 8;
  if (src) {
    memcpy((char*)l->items + l->count * es, src, (size_t)es);
  } else {
    memset((char*)l->items + l->count * es, 0, (size_t)es);
  }
  l->count++;
}

void* hphl_list_pop_struct(void* p) {
  hphl_list_require(p, "Pop");
  HphlList* l = (HphlList*)p;
  if (l->count <= 0) hphl_list_check(-1, p);
  l->count--;
  long long es = l->elemSize > 0 ? l->elemSize : 8;
  void* out = hphl_shared_alloc((size_t)es);
  if (!out) {
    fprintf(stderr, "hphl: out of memory em list_pop_struct\n");
    exit(1);
  }
  HPHL_HDR_WORD(out) |= HPHL_HDR_NOSCAN_BIT;
  memcpy(out, (char*)l->items + l->count * es, (size_t)es);
  return out;
}

char* hphl_join(void* listHandle, const char* sep) {
    HphlList* l = (HphlList*)listHandle;
    if (!l || l->count <= 0) {
        char* empty = (char*)hphl_str_alloc_exact(0);
        return empty;
    }
    if (!sep) sep = "";
    int64_t exSep = hphl_str_exact_len(sep);
    size_t lsep = exSep >= 0 ? (size_t)exSep : strlen(sep);
    size_t total = 0;
    long long* items = (long long*)l->items;
    for (long long i = 0; i < l->count; i++) {
        const char* piece = (const char*)(intptr_t)items[i];
        if (piece) {
            int64_t ex = hphl_str_exact_len(piece);
            total += (ex >= 0 ? (size_t)ex : strlen(piece));
        }
        if (i + 1 < l->count) total += lsep;
    }
    char* out = (char*)hphl_str_alloc_exact(total);
    char* o = out;
    for (long long i = 0; i < l->count; i++) {
        const char* piece = (const char*)(intptr_t)items[i];
        if (piece) {
            int64_t ex = hphl_str_exact_len(piece);
            size_t lp = ex >= 0 ? (size_t)ex : strlen(piece);
            if (lp > 0) { memcpy(o, piece, lp); o += lp; }
        }
        if (i < l->count - 1 && lsep > 0) { memcpy(o, sep, lsep); o += lsep; }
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
  out->scan = src ? src->scan : 1;
  if (count == 0) {
    out->items = NULL;
  } else {
    out->items = hphl_gc_alloc_array((size_t)count * (size_t)es);
    if (!out->items) {
      fprintf(stderr, "hphl: out of memory em list_slice\n");
      exit(1);
    }
    if (!out->scan) {
      HPHL_HDR_WORD(out->items) |= HPHL_HDR_NOSCAN_BIT;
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
    hphl_report_dbg_exc(2, m);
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
    hphl_report_dbg_exc(3, m);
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

/* flags empacotados em hphl_map_new_typed / hphl_set_new_typed:
 *   bits 0..3 : keyKind (0=scalar, 1=string, 2=bool, 3=char, 4=pod_struct)
 *   bit 4     : scanKey (1 = GC deve varrer buffer de chaves)
 *   bit 5     : scanVal (1 = GC deve varrer buffer de valores)
 *   bit 6     : valIsStruct (1 = valor é struct por valor, v é ptr para bytes)
 */
#define HPHL_COLL_KIND_MASK     0x0F
#define HPHL_COLL_SCAN_KEY_BIT  0x10
#define HPHL_COLL_SCAN_VAL_BIT  0x20
#define HPHL_COLL_VAL_STRUCT    0x40

typedef struct {
  long long count;
  long long capacity;
  void *keys;         /* cap * keySize bytes (GC array, NOSCAN se !scanKey) */
  void *vals;         /* cap * valSize bytes (GC array, NOSCAN se !scanVal) */
  char *occupied;     /* controle SwissTable: capacity + 16 bytes de espelho */
  long long keySize;  /* largura exata em bytes (1, 2, 4, 8 ou sizeof(Struct)) */
  long long valSize;  /* largura exata em bytes (1, 2, 4, 8 ou sizeof(Struct)) */
  int keyKind;        /* 0 scalar, 1 string, 2 bool, 3 char, 4 pod struct */
  int scanKey;        /* 0 = NOSCAN, 1 = GC scan + write barrier */
  int scanVal;        /* 0 = NOSCAN, 1 = GC scan + write barrier */
  int valIsStruct;    /* 1 = copiar valSize bytes de/para ponteiro de struct */
} HphlMap;

typedef struct {
  long long count;
  long long capacity;
  void *keys;         /* cap * elemSize bytes (GC array, NOSCAN se !scanKey) */
  char *occupied;     /* controle SwissTable: capacity + 16 bytes de espelho */
  long long elemSize; /* largura exata em bytes (1, 2, 4, 8 ou sizeof(Struct)) */
  int keyKind;        /* 0 scalar, 1 string, 2 bool, 3 char, 4 pod struct */
  int scanKey;        /* 0 = NOSCAN, 1 = GC scan + write barrier */
} HphlSet;

static inline unsigned char hphl_swiss_h2(unsigned long long hash) {
  return (unsigned char)((hash >> 57) & 0x7F);
}

static inline unsigned long long hphl_mix64(unsigned long long k) {
  k ^= k >> 33;
  k *= 0xff51afd7ed558ccdULL;
  k ^= k >> 33;
  k *= 0xc4ceb9fe1a85ec53ULL;
  k ^= k >> 33;
  return k;
}

static inline unsigned long long hphl_fnv1a_bytes(const void *data, size_t len) {
  const unsigned char *p = (const unsigned char *)data;
  unsigned long long h = 14695981039346656037ULL;
  for (size_t i = 0; i < len; i++) {
    h ^= (unsigned long long)p[i];
    h *= 1099511628211ULL;
  }
  return h;
}

static inline unsigned long long hphl_read_scalar_bytes(const void *slot, long long sz) {
  switch (sz) {
    case 1: return (unsigned long long)(*(const uint8_t *)slot);
    case 2: { uint16_t v; memcpy(&v, slot, 2); return (unsigned long long)v; }
    case 4: { uint32_t v; memcpy(&v, slot, 4); return (unsigned long long)v; }
    default: { uint64_t v; memcpy(&v, slot, 8); return (unsigned long long)v; }
  }
}

static inline void hphl_write_scalar_bytes(void *slot, long long sz, unsigned long long val) {
  switch (sz) {
    case 1: *(uint8_t *)slot = (uint8_t)val; break;
    case 2: { uint16_t v = (uint16_t)val; memcpy(slot, &v, 2); break; }
    case 4: { uint32_t v = (uint32_t)val; memcpy(slot, &v, 4); break; }
    default: { uint64_t v = (uint64_t)val; memcpy(slot, &v, 8); break; }
  }
}

static inline unsigned long long hphl_mask_scalar(long long val, long long sz) {
  unsigned long long u = (unsigned long long)val;
  switch (sz) {
    case 1: return u & 0xFFULL;
    case 2: return u & 0xFFFFULL;
    case 4: return u & 0xFFFFFFFFULL;
    default: return u;
  }
}

static unsigned long long hphl_key_hash_arg(long long key, int kind, long long keySize) {
  if (kind == 1) {
    const char *s = (const char *)key;
    if (!s) return 0;
    unsigned long long h = 5381;
    for (const char *p = s; *p; p++) h = ((h << 5) + h) + (unsigned char)*p;
    return hphl_mix64(h);
  }
  if (kind == 4) {
    const void *p = (const void *)key;
    if (!p) return 0;
    return hphl_fnv1a_bytes(p, (size_t)keySize);
  }
  return hphl_mix64(hphl_mask_scalar(key, keySize));
}

static unsigned long long hphl_key_hash_slot(const void *slot, int kind, long long keySize) {
  if (kind == 1) {
    const char *s = NULL;
    memcpy(&s, slot, sizeof(const char *));
    return hphl_key_hash_arg((long long)(intptr_t)s, 1, 8);
  }
  if (kind == 4) {
    return hphl_fnv1a_bytes(slot, (size_t)keySize);
  }
  return hphl_mix64(hphl_read_scalar_bytes(slot, keySize));
}

static int hphl_key_eq_slot(const void *slot, long long argKey, int kind, long long keySize) {
  if (kind == 1) {
    const char *sa = NULL;
    memcpy(&sa, slot, sizeof(const char *));
    const char *sb = (const char *)argKey;
    if (sa == sb) return 1;
    if (!sa || !sb) return 0;
    return strcmp(sa, sb) == 0;
  }
  if (kind == 4) {
    const void *pb = (const void *)argKey;
    if (!pb) return 0;
    return memcmp(slot, pb, (size_t)keySize) == 0;
  }
  return hphl_read_scalar_bytes(slot, keySize) == hphl_mask_scalar(argKey, keySize);
}

static inline void hphl_swiss_set_ctrl_raw(char *occupied, long long cap, size_t idx, char val) {
  occupied[idx] = val;
  if (idx < 16) {
    occupied[cap + (long long)idx] = val;
  }
}

static long long hphl_swiss_find_raw(const void *keys, const char *occupied, long long cap,
                                     long long keySize, int keyKind,
                                     long long k, unsigned long long h) {
  unsigned char h2 = hphl_swiss_h2(h);
  size_t mask = (size_t)(cap - 1);
  size_t idx = (size_t)h & mask;
  size_t step = 0;
  const char *kbase = (const char *)keys;

  for (;;) {
#if defined(__x86_64__) || defined(__i386__)
    __m128i group = _mm_loadu_si128((__m128i const *)(occupied + idx));
    __m128i match = _mm_cmpeq_epi8(group, _mm_set1_epi8((char)h2));
    unsigned m_match = (unsigned)_mm_movemask_epi8(match);
    while (m_match != 0) {
      int bit = __builtin_ctz(m_match);
      size_t slot = (idx + (size_t)bit) & mask;
      if (hphl_key_eq_slot(kbase + slot * (size_t)keySize, k, keyKind, keySize)) {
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
      char c = occupied[slot];
      if ((unsigned char)c == h2 &&
          hphl_key_eq_slot(kbase + slot * (size_t)keySize, k, keyKind, keySize)) {
        return (long long)slot;
      }
      if (c == HPHL_SWISS_EMPTY) return -1;
    }
#endif
    step += 16;
    if (step >= (size_t)cap) break;
    idx = (idx + step) & mask;
  }
  return -1;
}

static size_t hphl_swiss_find_free_raw(const char *occupied, long long cap, unsigned long long h) {
  size_t mask = (size_t)(cap - 1);
  size_t idx = (size_t)h & mask;
  size_t step = 0;

  for (;;) {
#if defined(__x86_64__) || defined(__i386__)
    __m128i group = _mm_loadu_si128((__m128i const *)(occupied + idx));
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
      char c = occupied[slot];
      if (c == HPHL_SWISS_EMPTY || c == HPHL_SWISS_DELETED) {
        return slot;
      }
    }
#endif
    step += 16;
    idx = (idx + step) & mask;
  }
}

void* hphl_map_new_typed(long long keySize, long long valSize, long long flags) {
  if (keySize <= 0) keySize = 8;
  if (valSize <= 0) valSize = 8;
  HphlMap *m = (HphlMap *)hphl_shared_alloc(sizeof(HphlMap));
  if (!m) { fprintf(stderr, "hphl: out of memory em map_new\n"); exit(1); }
  long long cap = HPHL_SWISS_INITIAL_CAP;
  int keyKind = (int)(flags & HPHL_COLL_KIND_MASK);
  int scanKey = (flags & HPHL_COLL_SCAN_KEY_BIT) ? 1 : 0;
  int scanVal = (flags & HPHL_COLL_SCAN_VAL_BIT) ? 1 : 0;
  int valIsStruct = (flags & HPHL_COLL_VAL_STRUCT) ? 1 : 0;
  m->count = 0;
  m->capacity = cap;
  m->keySize = keySize;
  m->valSize = valSize;
  m->keyKind = keyKind;
  m->scanKey = scanKey;
  m->scanVal = scanVal;
  m->valIsStruct = valIsStruct;
  m->keys = hphl_gc_alloc_array((size_t)cap * (size_t)keySize);
  m->vals = hphl_gc_alloc_array((size_t)cap * (size_t)valSize);
  m->occupied = (char *)malloc((size_t)(cap + 16));
  if (!m->keys || !m->vals || !m->occupied) { fprintf(stderr, "hphl: oom map\n"); exit(1); }
  if (!scanKey) HPHL_HDR_WORD(m->keys) |= HPHL_HDR_NOSCAN_BIT;
  if (!scanVal) HPHL_HDR_WORD(m->vals) |= HPHL_HDR_NOSCAN_BIT;
  memset(m->occupied, HPHL_SWISS_EMPTY, (size_t)(cap + 16));
  return m;
}

void* hphl_map_new(long long keyKind) {
  long long flags = (keyKind & HPHL_COLL_KIND_MASK) |
                    (keyKind == 1 ? HPHL_COLL_SCAN_KEY_BIT : 0) |
                    HPHL_COLL_SCAN_VAL_BIT;
  return hphl_map_new_typed(8, 8, flags);
}

void hphl_map_free(void *p) {
  HphlMap *m = (HphlMap *)p;
  if (!m) return;
  if (m->keys) hphl_shared_release(m->keys);
  if (m->vals) hphl_shared_release(m->vals);
  free(m->occupied);
  hphl_shared_release(m);
}

static void hphl_map_grow(HphlMap *m) {
  long long old_cap = m->capacity;
  long long nc = old_cap * 2;
  size_t ks = (size_t)m->keySize;
  size_t vs = (size_t)m->valSize;
  void *nk = hphl_gc_alloc_array((size_t)nc * ks);
  void *nv = hphl_gc_alloc_array((size_t)nc * vs);
  char *no = (char *)malloc((size_t)(nc + 16));
  if (!nk || !nv || !no) { fprintf(stderr, "hphl: oom map grow\n"); exit(1); }
  if (!m->scanKey) HPHL_HDR_WORD(nk) |= HPHL_HDR_NOSCAN_BIT;
  if (!m->scanVal) HPHL_HDR_WORD(nv) |= HPHL_HDR_NOSCAN_BIT;
  memset(no, HPHL_SWISS_EMPTY, (size_t)(nc + 16));

  const char *old_k = (const char *)m->keys;
  const char *old_v = (const char *)m->vals;
  char *new_k = (char *)nk;
  char *new_v = (char *)nv;

  for (long long i = 0; i < old_cap; i++) {
    char c = m->occupied[i];
    if (c != HPHL_SWISS_EMPTY && c != HPHL_SWISS_DELETED) {
      const void *src_k = old_k + (size_t)i * ks;
      unsigned long long h = hphl_key_hash_slot(src_k, m->keyKind, m->keySize);
      size_t slot = hphl_swiss_find_free_raw(no, nc, h);
      memcpy(new_k + slot * ks, src_k, ks);
      memcpy(new_v + slot * vs, old_v + (size_t)i * vs, vs);
      hphl_swiss_set_ctrl_raw(no, nc, slot, (char)hphl_swiss_h2(h));
    }
  }

  void *prev_keys = m->keys;
  void *prev_vals = m->vals;
  char *prev_occ = m->occupied;

  m->keys = nk;
  m->vals = nv;
  m->occupied = no;
  m->capacity = nc;

  if (prev_keys) hphl_shared_release(prev_keys);
  if (prev_vals) hphl_shared_release(prev_vals);
  free(prev_occ);

  /* BUG-V2-019 FIX: barreiras para AMBOS m->keys e m->vals quando mapa old cresce */
  if (__builtin_expect((HPHL_HDR_WORD(m) & HPHL_HDR_GEN_BIT) != 0, 0)) {
    hphl_write_barrier_slow(m, (void *)&m->keys);
    hphl_write_barrier_slow(m, (void *)&m->vals);
  }
}

static void hphl_map_require(void *p, const char *op) {
  if (p) return;
  char m[256];
  snprintf(m, sizeof m, "NullReferenceError: map nulo em map.%s()%s", op,
           hphl_err_where());
  fprintf(stderr, "hphl: panic: %s\n", m);
  hphl_report_dbg_exc(11, m);
  exit(1);
}

static inline void hphl_map_store_val(HphlMap *m, size_t slot, long long v) {
  char *dst = (char *)m->vals + slot * (size_t)m->valSize;
  if (m->valIsStruct) {
    if (v) memcpy(dst, (const void *)v, (size_t)m->valSize);
    else memset(dst, 0, (size_t)m->valSize);
  } else {
    hphl_write_scalar_bytes(dst, m->valSize, (unsigned long long)v);
  }
  if (m->scanVal) {
    if (__builtin_expect((HPHL_HDR_WORD(m->vals) & HPHL_HDR_GEN_BIT) != 0, 0)) {
      hphl_write_barrier_slow(m->vals, (void *)dst);
    }
  }
}

void hphl_map_put(void *p, long long k, long long v) {
  hphl_map_require(p, "Put");
  HphlMap *m = (HphlMap *)p;
  unsigned long long h = hphl_key_hash_arg(k, m->keyKind, m->keySize);

  long long slot = hphl_swiss_find_raw(m->keys, m->occupied, m->capacity,
                                       m->keySize, m->keyKind, k, h);
  if (slot >= 0) {
    hphl_map_store_val(m, (size_t)slot, v);
    return;
  }

  if (m->count * 4 >= m->capacity * 3) {
    hphl_map_grow(m);
  }

  size_t free_slot = hphl_swiss_find_free_raw(m->occupied, m->capacity, h);
  char *kdst = (char *)m->keys + free_slot * (size_t)m->keySize;
  if (m->keyKind == 4) {
    if (k) memcpy(kdst, (const void *)k, (size_t)m->keySize);
    else memset(kdst, 0, (size_t)m->keySize);
  } else {
    hphl_write_scalar_bytes(kdst, m->keySize, (unsigned long long)k);
  }
  hphl_map_store_val(m, free_slot, v);
  hphl_swiss_set_ctrl_raw(m->occupied, m->capacity, free_slot, (char)hphl_swiss_h2(h));
  m->count++;

  if (m->scanKey) {
    if (__builtin_expect((HPHL_HDR_WORD(m->keys) & HPHL_HDR_GEN_BIT) != 0, 0)) {
      hphl_write_barrier_slow(m->keys, (void *)kdst);
    }
  }
}

long long hphl_map_get(void *p, long long k) {
  hphl_map_require(p, "Get");
  HphlMap *m = (HphlMap *)p;
  unsigned long long h = hphl_key_hash_arg(k, m->keyKind, m->keySize);
  long long slot = hphl_swiss_find_raw(m->keys, m->occupied, m->capacity,
                                       m->keySize, m->keyKind, k, h);
  if (m->valIsStruct) {
    void *out = hphl_gc_alloc_array((size_t)m->valSize);
    if (!out) { fprintf(stderr, "hphl: oom map_get struct\n"); exit(1); }
    if (!m->scanVal) HPHL_HDR_WORD(out) |= HPHL_HDR_NOSCAN_BIT;
    if (slot >= 0) {
      const char *src = (const char *)m->vals + (size_t)slot * (size_t)m->valSize;
      memcpy(out, src, (size_t)m->valSize);
    } else {
      memset(out, 0, (size_t)m->valSize);
    }
    return (long long)(intptr_t)out;
  }
  if (slot >= 0) {
    const char *src = (const char *)m->vals + (size_t)slot * (size_t)m->valSize;
    return (long long)hphl_read_scalar_bytes(src, m->valSize);
  }
  return 0;
}

long long hphl_map_contains(void *p, long long k) {
  hphl_map_require(p, "Contains");
  HphlMap *m = (HphlMap *)p;
  unsigned long long h = hphl_key_hash_arg(k, m->keyKind, m->keySize);
  long long slot = hphl_swiss_find_raw(m->keys, m->occupied, m->capacity,
                                       m->keySize, m->keyKind, k, h);
  return slot >= 0 ? 1 : 0;
}

long long hphl_map_remove(void *p, long long k) {
  hphl_map_require(p, "Remove");
  HphlMap *m = (HphlMap *)p;
  unsigned long long h = hphl_key_hash_arg(k, m->keyKind, m->keySize);
  long long slot = hphl_swiss_find_raw(m->keys, m->occupied, m->capacity,
                                       m->keySize, m->keyKind, k, h);
  if (slot >= 0) {
    hphl_swiss_set_ctrl_raw(m->occupied, m->capacity, (size_t)slot, HPHL_SWISS_DELETED);
    m->count--;
    return 1;
  }
  return 0;
}

void hphl_map_clear(void *p) {
  hphl_map_require(p, "Clear");
  HphlMap *m = (HphlMap *)p;
  memset(m->occupied, HPHL_SWISS_EMPTY, (size_t)(m->capacity + 16));
  m->count = 0;
}

long long hphl_map_len(void *p) {
  hphl_map_require(p, "Length");
  return ((HphlMap *)p)->count;
}

/* =========================================================================
 * v2 LANG-V2-005: HphlSet — conjunto nativo SwissTable SIMD (sem array vals)
 * ========================================================================= */

static void hphl_set_require(void *p, const char *op) {
  if (p) return;
  char m[256];
  snprintf(m, sizeof m, "NullReferenceError: set nulo em set.%s()%s", op,
           hphl_err_where());
  fprintf(stderr, "hphl: panic: %s\n", m);
  hphl_report_dbg_exc(11, m);
  exit(1);
}

void* hphl_set_new_typed(long long elemSize, long long flags) {
  if (elemSize <= 0) elemSize = 8;
  HphlSet *s = (HphlSet *)hphl_shared_alloc(sizeof(HphlSet));
  if (!s) { fprintf(stderr, "hphl: out of memory em set_new\n"); exit(1); }
  long long cap = HPHL_SWISS_INITIAL_CAP;
  int keyKind = (int)(flags & HPHL_COLL_KIND_MASK);
  int scanKey = (flags & HPHL_COLL_SCAN_KEY_BIT) ? 1 : 0;
  s->count = 0;
  s->capacity = cap;
  s->elemSize = elemSize;
  s->keyKind = keyKind;
  s->scanKey = scanKey;
  s->keys = hphl_gc_alloc_array((size_t)cap * (size_t)elemSize);
  s->occupied = (char *)malloc((size_t)(cap + 16));
  if (!s->keys || !s->occupied) { fprintf(stderr, "hphl: oom set\n"); exit(1); }
  if (!scanKey) HPHL_HDR_WORD(s->keys) |= HPHL_HDR_NOSCAN_BIT;
  memset(s->occupied, HPHL_SWISS_EMPTY, (size_t)(cap + 16));
  return s;
}

void hphl_set_free(void *p) {
  HphlSet *s = (HphlSet *)p;
  if (!s) return;
  if (s->keys) hphl_shared_release(s->keys);
  free(s->occupied);
  hphl_shared_release(s);
}

static void hphl_set_grow(HphlSet *s) {
  long long old_cap = s->capacity;
  long long nc = old_cap * 2;
  size_t es = (size_t)s->elemSize;
  void *nk = hphl_gc_alloc_array((size_t)nc * es);
  char *no = (char *)malloc((size_t)(nc + 16));
  if (!nk || !no) { fprintf(stderr, "hphl: oom set grow\n"); exit(1); }
  if (!s->scanKey) HPHL_HDR_WORD(nk) |= HPHL_HDR_NOSCAN_BIT;
  memset(no, HPHL_SWISS_EMPTY, (size_t)(nc + 16));

  const char *old_k = (const char *)s->keys;
  char *new_k = (char *)nk;

  for (long long i = 0; i < old_cap; i++) {
    char c = s->occupied[i];
    if (c != HPHL_SWISS_EMPTY && c != HPHL_SWISS_DELETED) {
      const void *src_k = old_k + (size_t)i * es;
      unsigned long long h = hphl_key_hash_slot(src_k, s->keyKind, s->elemSize);
      size_t slot = hphl_swiss_find_free_raw(no, nc, h);
      memcpy(new_k + slot * es, src_k, es);
      hphl_swiss_set_ctrl_raw(no, nc, slot, (char)hphl_swiss_h2(h));
    }
  }

  void *prev_keys = s->keys;
  char *prev_occ = s->occupied;
  s->keys = nk;
  s->occupied = no;
  s->capacity = nc;

  if (prev_keys) hphl_shared_release(prev_keys);
  free(prev_occ);

  if (__builtin_expect((HPHL_HDR_WORD(s) & HPHL_HDR_GEN_BIT) != 0, 0)) {
    hphl_write_barrier_slow(s, (void *)&s->keys);
  }
}

long long hphl_set_add(void *p, long long elem) {
  hphl_set_require(p, "Add");
  HphlSet *s = (HphlSet *)p;
  unsigned long long h = hphl_key_hash_arg(elem, s->keyKind, s->elemSize);

  long long slot = hphl_swiss_find_raw(s->keys, s->occupied, s->capacity,
                                       s->elemSize, s->keyKind, elem, h);
  if (slot >= 0) return 0; /* já presente */

  if (s->count * 4 >= s->capacity * 3) {
    hphl_set_grow(s);
  }

  size_t free_slot = hphl_swiss_find_free_raw(s->occupied, s->capacity, h);
  char *kdst = (char *)s->keys + free_slot * (size_t)s->elemSize;
  if (s->keyKind == 4) {
    if (elem) memcpy(kdst, (const void *)elem, (size_t)s->elemSize);
    else memset(kdst, 0, (size_t)s->elemSize);
  } else {
    hphl_write_scalar_bytes(kdst, s->elemSize, (unsigned long long)elem);
  }
  hphl_swiss_set_ctrl_raw(s->occupied, s->capacity, free_slot, (char)hphl_swiss_h2(h));
  s->count++;

  if (s->scanKey) {
    if (__builtin_expect((HPHL_HDR_WORD(s->keys) & HPHL_HDR_GEN_BIT) != 0, 0)) {
      hphl_write_barrier_slow(s->keys, (void *)kdst);
    }
  }
  return 1;
}

long long hphl_set_contains(void *p, long long elem) {
  hphl_set_require(p, "Contains");
  HphlSet *s = (HphlSet *)p;
  unsigned long long h = hphl_key_hash_arg(elem, s->keyKind, s->elemSize);
  long long slot = hphl_swiss_find_raw(s->keys, s->occupied, s->capacity,
                                       s->elemSize, s->keyKind, elem, h);
  return slot >= 0 ? 1 : 0;
}

long long hphl_set_remove(void *p, long long elem) {
  hphl_set_require(p, "Remove");
  HphlSet *s = (HphlSet *)p;
  unsigned long long h = hphl_key_hash_arg(elem, s->keyKind, s->elemSize);
  long long slot = hphl_swiss_find_raw(s->keys, s->occupied, s->capacity,
                                       s->elemSize, s->keyKind, elem, h);
  if (slot >= 0) {
    hphl_swiss_set_ctrl_raw(s->occupied, s->capacity, (size_t)slot, HPHL_SWISS_DELETED);
    s->count--;
    return 1;
  }
  return 0;
}

void hphl_set_clear(void *p) {
  hphl_set_require(p, "Clear");
  HphlSet *s = (HphlSet *)p;
  memset(s->occupied, HPHL_SWISS_EMPTY, (size_t)(s->capacity + 16));
  s->count = 0;
}

long long hphl_set_len(void *p) {
  hphl_set_require(p, "Length");
  return ((HphlSet *)p)->count;
}

long long hphl_set_next_slot(void *p, long long startSlot) {
  hphl_set_require(p, "Foreach");
  HphlSet *s = (HphlSet *)p;
  if (startSlot < 0) startSlot = 0;
  for (long long i = startSlot; i < s->capacity; i++) {
    char c = s->occupied[i];
    if (c != HPHL_SWISS_EMPTY && c != HPHL_SWISS_DELETED) return i;
  }
  return -1;
}

long long hphl_set_key_at(void *p, long long slot) {
  hphl_set_require(p, "Foreach");
  HphlSet *s = (HphlSet *)p;
  if (slot < 0 || slot >= s->capacity) return 0;
  const char *src = (const char *)s->keys + (size_t)slot * (size_t)s->elemSize;
  if (s->keyKind == 4) {
    void *out = hphl_gc_alloc_array((size_t)s->elemSize);
    if (!out) { fprintf(stderr, "hphl: oom set_key_at struct\n"); exit(1); }
    if (!s->scanKey) HPHL_HDR_WORD(out) |= HPHL_HDR_NOSCAN_BIT;
    memcpy(out, src, (size_t)s->elemSize);
    return (long long)(intptr_t)out;
  }
  return (long long)hphl_read_scalar_bytes(src, s->elemSize);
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

