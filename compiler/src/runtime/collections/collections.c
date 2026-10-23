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
void hphl_list_check(long long index, void* p);
typedef struct {
  long long count;
  long long capacity;
  long long* items;
} HphlList;

void* hphl_list_new(void) {
  HphlList* l = (HphlList*)hphl_shared_alloc(sizeof(HphlList));
  if (!l) {
    fprintf(stderr, "hphl: out of memory em list_new\n");
    exit(1);
  }
  l->count = 0;
  l->capacity = 0;
  l->items = NULL;
  return l;
}
// B11: cria list com capacidade inicial n (evita realocações durante Add)
void* hphl_list_with_cap(long long n) {
  HphlList* l = (HphlList*)hphl_shared_alloc(sizeof(HphlList));
  if (!l) {
    fprintf(stderr, "hphl: out of memory em list_with_cap\n");
    exit(1);
  }
  l->count = 0;
  l->capacity = n > 0 ? n : 0;
  l->items = NULL;
  if (l->capacity > 0) {
    l->items = (long long*)hphl_gc_alloc_array((size_t)l->capacity * sizeof(long long));
    if (!l->items) {
      fprintf(stderr, "hphl: out of memory em list_with_cap items\n");
      exit(1);
    }
  }
  return l;
}

void hphl_list_free(void* p) {
  HphlList* l = (HphlList*)p;
  if (!l) return;
  if (l->items) hphl_shared_release(l->items);
  hphl_shared_release(l);
}

static void hphl_list_grow(HphlList* l) {
  if (l->capacity > SIZE_MAX / 2 / sizeof(long long)) {
    fprintf(stderr, "hphl: list capacity overflow\n");
    exit(1);
  }
  long long nc = l->capacity ? l->capacity * 2 : 8;
  /* Buffer rastreado novo + copia + libera o antigo (realloc direto
   * quebraria o registro GC). */
  long long* ni = (long long*)hphl_gc_alloc_array((size_t)nc * sizeof(long long));
  if (!ni) {
    fprintf(stderr, "hphl: out of memory em list_add\n");
    exit(1);
  }
  if (l->items) {
    memcpy(ni, l->items, (size_t)l->count * sizeof(long long));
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
  l->items[l->count++] = v;
  /* v pode ser ponteiro jovem num buffer promovido → barreira (apenas se l for old) */
  unsigned long long* hdr = (unsigned long long*)p - 2;
  if (__builtin_expect((hdr[1] & (1ULL << 32)) != 0, 0)) {
    hphl_write_barrier_slow(p, &l->items[l->count - 1]);
  }
}

void hphl_list_add_f(void* p, double v) {
  if (!p) return;
  HphlList* l = (HphlList*)p;
  if (l->count == l->capacity) hphl_list_grow(l);
  memcpy(l->items + l->count, &v, sizeof(double));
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

/* list.Pop(): remove e devolve o último elemento (8 bytes brutos — o chamador
   interpreta como i64, double ou ponteiro, igual à leitura por índice).
   Lista vazia cai no mesmo erro de OOB da indexação ("Índice -1 ..."), em vez
   de ler antes do buffer. Não encolhe a capacidade (reuso em Add seguinte). */
long long hphl_list_pop(void* p) {
  hphl_list_require(p, "Pop");
  HphlList* l = (HphlList*)p;
  if (l->count <= 0) hphl_list_check(-1, p);
  return l->items[--l->count];
}

char* hphl_join(void* listHandle, const char* sep) {
    HphlList* l = (HphlList*)listHandle;
    size_t lsep = strlen(sep);
    size_t total = 0;
    for (long long i = 0; i < l->count; i++)
        total += strlen((const char*)(intptr_t)l->items[i]) + lsep;
    if (total > 0) total -= lsep;
    char* out = (char*)hphl_str_alloc(total + 1);
    char* o = out;
    for (long long i = 0; i < l->count; i++) {
        const char* piece = (const char*)(intptr_t)l->items[i];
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
    for (long long i = 0; i < l->count; i++) {
        const char* s = (const char*)(intptr_t)l->items[i];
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
  HphlList* out = (HphlList*)hphl_shared_alloc(sizeof(HphlList));
  if (!out) {
    fprintf(stderr, "hphl: out of memory em list_slice\n");
    exit(1);
  }
  out->count = count;
  out->capacity = count;
  if (count == 0) {
    out->items = NULL;
  } else {
    out->items = (long long*)hphl_gc_alloc_array((size_t)count * 8);
    if (!out->items) {
      fprintf(stderr, "hphl: out of memory em list_slice\n");
      exit(1);
    }
    if (src->items)
      memcpy(out->items, (const char*)src->items + from * elemSize,
             (size_t)count * elemSize);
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

/* map<K,V> dinÃ¢mico (M10.1) â€” tabela hash aberta simples com linear probing */
typedef struct {
  long long count;
  long long capacity;
  long long *keys;
  long long *vals;
  char *occupied; // 0 vazio, 1 ocupado, 2 tombstone
  int keyKind; // 0 int, 1 string, 2 bool, 3 char
} HphlMap;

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
void* hphl_map_new(long long keyKind) {
  HphlMap *m=(HphlMap*)hphl_shared_alloc(sizeof(HphlMap));
  if (!m) { fprintf(stderr,"hphl: out of memory em map_new\n"); exit(1); }
  m->count=0; m->capacity=8;
  m->keys=(long long*)hphl_gc_alloc_array(8*sizeof(long long));
  m->vals=(long long*)hphl_gc_alloc_array(8*sizeof(long long));
  m->occupied=(char*)calloc(8,1); /* bytes: nunca varrido, free explicito */
  m->keyKind=(int)keyKind;
  if (!m->keys||!m->vals||!m->occupied){fprintf(stderr,"hphl: oom map\n");exit(1);}
  return m;
}
void hphl_map_free(void *p) {
  HphlMap *m=(HphlMap*)p;
  if (!m) return;
  if (m->keys) hphl_shared_release(m->keys);
  if (m->vals) hphl_shared_release(m->vals);
  free(m->occupied); hphl_shared_release(m);
}
static void hphl_map_grow(HphlMap *m) {
  long long nc=m->capacity*2;
  long long *nk=(long long*)hphl_gc_alloc_array((size_t)nc*sizeof(long long));
  long long *nv=(long long*)hphl_gc_alloc_array((size_t)nc*sizeof(long long));
  char *no=(char*)calloc((size_t)nc,1);
  if (!nk||!nv||!no){fprintf(stderr,"hphl: oom map grow\n");exit(1);}
  for (long long i=0;i<m->capacity;i++) if (m->occupied[i]==1) {
    unsigned long long h=hphl_map_hash(m->keys[i],m->keyKind);
    for (long long j=0;j<nc;j++){ long long idx=(h+j)%nc; if(!no[idx]){ nk[idx]=m->keys[i]; nv[idx]=m->vals[i]; no[idx]=1; break; }}
  }
  if (m->keys) hphl_shared_release(m->keys);
  if (m->vals) hphl_shared_release(m->vals);
  free(m->occupied);
  m->keys=nk; m->vals=nv; m->occupied=no; m->capacity=nc;
  /* Mesmo invariante da lista: arrays novos (young) precisam ser
   * alcancaveis a partir de um mapa old via card mark/remembered set. */
  hphl_write_barrier_slow(m, (void*)&m->keys);
}
/* Mapa nulo: sem esta guarda, m->count em p NULL e um ACCESS VIOLATION sem
   diagnostico. Panic descritivo com arquivo:linha. */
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
  HphlMap *m=(HphlMap*)p;
  if (m->count*4 >= m->capacity*3) hphl_map_grow(m); /* M_RV1 F6: 0.75 load factor */
  unsigned long long h=hphl_map_hash(k,m->keyKind);
  long long firstTomb=-1;
  for (long long j=0;j<m->capacity;j++){ long long idx=(h+j)%m->capacity;
    if (m->occupied[idx]==0){ long long use= firstTomb>=0?firstTomb:idx; m->keys[use]=k; m->vals[use]=v; m->occupied[use]=1; m->count++; hphl_write_barrier_slow(m->keys, &m->keys[use]); return; }
    if (m->occupied[idx]==2 && firstTomb<0) firstTomb=idx;
    if (m->occupied[idx]==1 && hphl_map_eq(m->keys[idx],k,m->keyKind)){ m->vals[idx]=v; hphl_write_barrier_slow(m->vals, &m->vals[idx]); return; }
  }
  if (firstTomb>=0){ m->keys[firstTomb]=k; m->vals[firstTomb]=v; m->occupied[firstTomb]=1; m->count++; hphl_write_barrier_slow(m->keys, &m->keys[firstTomb]); return; }
  hphl_map_grow(m); hphl_map_put(p,k,v);
}
long long hphl_map_get(void *p, long long k) {
  hphl_map_require(p, "Get");
  HphlMap *m=(HphlMap*)p;
  unsigned long long h=hphl_map_hash(k,m->keyKind);
  for (long long j=0;j<m->capacity;j++){ long long idx=(h+j)%m->capacity;
    if (m->occupied[idx]==0) break;
    if (m->occupied[idx]==1 && hphl_map_eq(m->keys[idx],k,m->keyKind)) return m->vals[idx];
  }
  return 0;
}
long long hphl_map_contains(void *p, long long k) {
  hphl_map_require(p, "Contains");
  HphlMap *m=(HphlMap*)p;
  unsigned long long h=hphl_map_hash(k,m->keyKind);
  for (long long j=0;j<m->capacity;j++){ long long idx=(h+j)%m->capacity;
    if (m->occupied[idx]==0) break;
    if (m->occupied[idx]==1 && hphl_map_eq(m->keys[idx],k,m->keyKind)) return 1;
  }
  return 0;
}
long long hphl_map_remove(void *p, long long k) {
  hphl_map_require(p, "Remove");
  HphlMap *m=(HphlMap*)p;
  unsigned long long h=hphl_map_hash(k,m->keyKind);
  for (long long j=0;j<m->capacity;j++){ long long idx=(h+j)%m->capacity;
    if (m->occupied[idx]==0) break;
    if (m->occupied[idx]==1 && hphl_map_eq(m->keys[idx],k,m->keyKind)){ m->occupied[idx]=2; m->count--; return 1; }
  }
  return 0;
}
void hphl_map_clear(void *p){ hphl_map_require(p, "Clear"); HphlMap *m=(HphlMap*)p; memset(m->occupied,0,m->capacity); m->count=0; }
long long hphl_map_len(void *p){ hphl_map_require(p, "Length"); return ((HphlMap*)p)->count; }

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

