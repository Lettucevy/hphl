/* mem.c — FFI v2: memória raw para interop com C/Vulkan.
 *
 * Permite montar structs C byte a byte (ex.: VkInstanceCreateInfo) e
 * passar seus endereços para `extern` via `ptr` + `addr_of`.
 * Ponteiros aqui NÃO são gerenciados pelo GC: o usuário aloca/libera.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sched.h>
#include <sys/mman.h>
#endif

/* runtime_api.h (core.c): alocador de strings gerenciadas pelo runtime. */
void* hphl_str_alloc(size_t n);

/* =========================================================================
 * Lock-striped power-of-2 native slab pool (4 KiB .. 4 MiB)
 *
 * Eliminates Windows Process Heap global lock contention (>16 KiB) and
 * VirtualFree cross-core IPI TLB shootdowns (>=512 KiB) when background
 * worker threads and the main thread rapidly allocate/free large raw buffers
 * (SdfGrid, TreeMeshBuf, TrimeshData CSR arrays, staging buffers).
 *
 * Safety: tracks every pool-owned 64 KiB OS page key in a 64-shard
 * open-addressing hash table so foreign CRT pointers passed to hphl_mem_free
 * safely fall back to free() without ever reading memory before `p`.
 * ========================================================================= */
#define HPHL_POOL_MIN_SHIFT 12 /* 4 KiB */
#define HPHL_POOL_MAX_SHIFT 22 /* 4 MiB */
#define HPHL_POOL_BUCKETS   (HPHL_POOL_MAX_SHIFT - HPHL_POOL_MIN_SHIFT + 1) /* 11 */
#define HPHL_POOL_MIN_SIZE  ((int64_t)1 << HPHL_POOL_MIN_SHIFT)
#define HPHL_POOL_MAX_SIZE  ((int64_t)1 << HPHL_POOL_MAX_SHIFT)
#define HPHL_POOL_SLAB_BYTES 65536u
#define HPHL_POOL_SUBSLAB_MAX_BUCKET 3 /* 4K, 8K, 16K, 32K carved from 64 KiB slabs */
#define HPHL_POOL_SHARDS    64

static const uint32_t hphl_pool_max_free[HPHL_POOL_BUCKETS] = {
  /* 4K..32K: slab-backed (never unmapped, bounded by max_slabs below) */
  4096, 2048, 1024, 512,
  /* 64K, 128K, 256K, 512K, 1M, 2M, 4M: bounded warm cache (~140 MiB peak max) */
  128, 96, 64, 64, 24, 12, 6
};
#define HPHL_POOL_MAX_SUBSLABS_PER_BUCKET 256 /* 16 MiB cap per small bucket */

typedef struct {
  volatile int lock;
  void* head;
  uint32_t free_count;
  uint32_t slabs_created;
  char pad[44]; /* avoid false sharing across buckets */
} HphlMemBucket;

typedef struct {
  uintptr_t key; /* (uintptr_t)base >> 16; 0 = empty */
  uint8_t bucket;
} HphlPageEntry;

typedef struct {
  volatile int lock;
  uint32_t count;
  uint32_t cap;
  HphlPageEntry* entries;
  char pad[40];
} HphlPageShard;

static HphlMemBucket hphl_mem_buckets[HPHL_POOL_BUCKETS];
static HphlPageShard hphl_page_shards[HPHL_POOL_SHARDS];

static inline void hphl_mem_spin_lock(volatile int* lk) {
  int spins = 0;
  while (__atomic_exchange_n(lk, 1, __ATOMIC_ACQUIRE) != 0) {
    while (__atomic_load_n(lk, __ATOMIC_RELAXED) != 0) {
      spins++;
      if (spins < 64) {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__)
        __asm__ __volatile__("pause");
#endif
      } else {
#ifdef _WIN32
        SwitchToThread();
#else
        sched_yield();
#endif
        spins = 0;
      }
    }
  }
}

static inline void hphl_mem_spin_unlock(volatile int* lk) {
  __atomic_store_n(lk, 0, __ATOMIC_RELEASE);
}

static inline uint32_t hphl_page_hash(uintptr_t key) {
  uint64_t x = (uint64_t)key;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  return (uint32_t)x;
}

static inline uint32_t hphl_page_shard_idx(uintptr_t key) {
  return (hphl_page_hash(key) >> 26) & (HPHL_POOL_SHARDS - 1);
}

static void* hphl_os_alloc_64k(size_t bytes) {
#ifdef _WIN32
  /* VirtualAlloc always returns 64 KiB aligned zero-filled memory */
  return VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
  size_t req = bytes + HPHL_POOL_SLAB_BYTES;
  void* raw = mmap(NULL, req, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (raw == MAP_FAILED) return NULL;
  uintptr_t addr = (uintptr_t)raw;
  uintptr_t aligned = (addr + (HPHL_POOL_SLAB_BYTES - 1)) & ~(uintptr_t)(HPHL_POOL_SLAB_BYTES - 1);
  size_t prefix = (size_t)(aligned - addr);
  size_t suffix = req - prefix - bytes;
  if (prefix > 0) munmap(raw, prefix);
  if (suffix > 0) munmap((void*)(aligned + bytes), suffix);
  return (void*)aligned;
#endif
}

static void hphl_os_free_64k(void* p, size_t bytes) {
#ifdef _WIN32
  (void)bytes;
  VirtualFree(p, 0, MEM_RELEASE);
#else
  munmap(p, bytes);
#endif
}

static int hphl_page_register(uintptr_t key, uint8_t bucket) {
  HphlPageShard* sh = &hphl_page_shards[hphl_page_shard_idx(key)];
  hphl_mem_spin_lock(&sh->lock);
  if (sh->cap == 0 || (sh->count + 1) * 2 >= sh->cap) {
    uint32_t new_cap = (sh->cap == 0) ? 64u : (sh->cap * 2u);
    HphlPageEntry* ne = (HphlPageEntry*)calloc(new_cap, sizeof(HphlPageEntry));
    if (!ne) {
      hphl_mem_spin_unlock(&sh->lock);
      return 0;
    }
    uint32_t nmask = new_cap - 1u;
    if (sh->entries) {
      for (uint32_t i = 0; i < sh->cap; i++) {
        if (sh->entries[i].key != 0) {
          uint32_t idx = hphl_page_hash(sh->entries[i].key) & nmask;
          while (ne[idx].key != 0) idx = (idx + 1u) & nmask;
          ne[idx] = sh->entries[i];
        }
      }
      free(sh->entries);
    }
    sh->entries = ne;
    sh->cap = new_cap;
  }
  uint32_t mask = sh->cap - 1u;
  uint32_t idx = hphl_page_hash(key) & mask;
  while (sh->entries[idx].key != 0) {
    if (sh->entries[idx].key == key) {
      sh->entries[idx].bucket = bucket;
      hphl_mem_spin_unlock(&sh->lock);
      return 1;
    }
    idx = (idx + 1u) & mask;
  }
  sh->entries[idx].key = key;
  sh->entries[idx].bucket = bucket;
  sh->count++;
  hphl_mem_spin_unlock(&sh->lock);
  return 1;
}

static int hphl_page_lookup(uintptr_t key, uint8_t* out_bucket) {
  HphlPageShard* sh = &hphl_page_shards[hphl_page_shard_idx(key)];
  hphl_mem_spin_lock(&sh->lock);
  if (sh->cap == 0 || sh->count == 0) {
    hphl_mem_spin_unlock(&sh->lock);
    return 0;
  }
  uint32_t mask = sh->cap - 1u;
  uint32_t idx = hphl_page_hash(key) & mask;
  while (sh->entries[idx].key != 0) {
    if (sh->entries[idx].key == key) {
      *out_bucket = sh->entries[idx].bucket;
      hphl_mem_spin_unlock(&sh->lock);
      return 1;
    }
    idx = (idx + 1u) & mask;
  }
  hphl_mem_spin_unlock(&sh->lock);
  return 0;
}

static void hphl_page_unregister(uintptr_t key) {
  HphlPageShard* sh = &hphl_page_shards[hphl_page_shard_idx(key)];
  hphl_mem_spin_lock(&sh->lock);
  if (sh->cap == 0 || sh->count == 0) {
    hphl_mem_spin_unlock(&sh->lock);
    return;
  }
  uint32_t mask = sh->cap - 1u;
  uint32_t idx = hphl_page_hash(key) & mask;
  while (sh->entries[idx].key != 0) {
    if (sh->entries[idx].key == key) {
      /* Knuth Algorithm R backward-shift deletion (zero tombstones) */
      uint32_t hole = idx;
      uint32_t j = (hole + 1u) & mask;
      while (sh->entries[j].key != 0) {
        uint32_t ideal = hphl_page_hash(sh->entries[j].key) & mask;
        if (((hole - ideal) & mask) < ((j - ideal) & mask)) {
          sh->entries[hole] = sh->entries[j];
          hole = j;
        }
        j = (j + 1u) & mask;
      }
      sh->entries[hole].key = 0;
      sh->entries[hole].bucket = 0;
      sh->count--;
      break;
    }
    idx = (idx + 1u) & mask;
  }
  hphl_mem_spin_unlock(&sh->lock);
}

static inline int hphl_pool_bucket_for_size(int64_t size) {
  uint64_t v = (uint64_t)(size - 1);
#if defined(__GNUC__) || defined(__clang__)
  int msb = 63 - __builtin_clzll(v);
#else
  int msb = 0;
  while (v >>= 1) msb++;
#endif
  return msb - (HPHL_POOL_MIN_SHIFT - 1);
}

/* aloca size bytes zerados; devolve NULL se size <= 0 ou sem memória */
void* hphl_mem_alloc(int64_t size) {
  if (size <= 0) return NULL;
  if (size < HPHL_POOL_MIN_SIZE || size > HPHL_POOL_MAX_SIZE) {
    return calloc((size_t)1, (size_t)size);
  }

  int b = hphl_pool_bucket_for_size(size);
  HphlMemBucket* bk = &hphl_mem_buckets[b];

  /* Fast path: pop warm page from per-bucket lock-striped free-list */
  hphl_mem_spin_lock(&bk->lock);
  void* p = bk->head;
  if (p != NULL) {
    bk->head = *(void**)p;
    bk->free_count--;
    hphl_mem_spin_unlock(&bk->lock);
    memset(p, 0, (size_t)size);
    return p;
  }
  if (b <= HPHL_POOL_SUBSLAB_MAX_BUCKET && bk->slabs_created >= HPHL_POOL_MAX_SUBSLABS_PER_BUCKET) {
    hphl_mem_spin_unlock(&bk->lock);
    return calloc((size_t)1, (size_t)size);
  }
  if (b <= HPHL_POOL_SUBSLAB_MAX_BUCKET) {
    bk->slabs_created++;
  }
  hphl_mem_spin_unlock(&bk->lock);

  /* Cold path: allocate 64 KiB aligned OS memory (already zero-filled by OS) */
  size_t slot_sz = (size_t)1u << (HPHL_POOL_MIN_SHIFT + b);
  size_t os_bytes = (b <= HPHL_POOL_SUBSLAB_MAX_BUCKET) ? (size_t)HPHL_POOL_SLAB_BYTES : slot_sz;
  void* base = hphl_os_alloc_64k(os_bytes);
  if (!base) {
    if (b <= HPHL_POOL_SUBSLAB_MAX_BUCKET) {
      hphl_mem_spin_lock(&bk->lock);
      if (bk->slabs_created > 0) bk->slabs_created--;
      hphl_mem_spin_unlock(&bk->lock);
    }
    return calloc((size_t)1, (size_t)size);
  }

  if (!hphl_page_register((uintptr_t)base >> 16, (uint8_t)b)) {
    hphl_os_free_64k(base, os_bytes);
    if (b <= HPHL_POOL_SUBSLAB_MAX_BUCKET) {
      hphl_mem_spin_lock(&bk->lock);
      if (bk->slabs_created > 0) bk->slabs_created--;
      hphl_mem_spin_unlock(&bk->lock);
    }
    return calloc((size_t)1, (size_t)size);
  }

  if (b <= HPHL_POOL_SUBSLAB_MAX_BUCKET) {
    /* Carve remaining slots 1..(n-1) into bucket free-list; return fresh zeroed slot 0 */
    size_t n = HPHL_POOL_SLAB_BYTES / slot_sz;
    if (n > 1) {
      void* chain_head = (char*)base + slot_sz;
      void* cur = chain_head;
      for (size_t i = 2; i < n; i++) {
        void* nxt = (char*)base + i * slot_sz;
        *(void**)cur = nxt;
        cur = nxt;
      }
      hphl_mem_spin_lock(&bk->lock);
      *(void**)cur = bk->head;
      bk->head = chain_head;
      bk->free_count += (uint32_t)(n - 1);
      hphl_mem_spin_unlock(&bk->lock);
    }
  }
  return base;
}

void hphl_mem_free(void* p) {
  if (!p) return;
  uintptr_t addr = (uintptr_t)p;
  if ((addr & 0xFFFu) != 0) {
    free(p);
    return;
  }

  uintptr_t key = addr >> 16;
  uint8_t b = 0;
  if (!hphl_page_lookup(key, &b) || b >= HPHL_POOL_BUCKETS) {
    free(p);
    return;
  }

  size_t slot_sz = (size_t)1u << (HPHL_POOL_MIN_SHIFT + b);
  if (b <= HPHL_POOL_SUBSLAB_MAX_BUCKET) {
    if ((addr & (slot_sz - 1u)) != 0) {
      free(p);
      return;
    }
    HphlMemBucket* bk = &hphl_mem_buckets[b];
    hphl_mem_spin_lock(&bk->lock);
    *(void**)p = bk->head;
    bk->head = p;
    bk->free_count++;
    hphl_mem_spin_unlock(&bk->lock);
    return;
  }

  /* Whole-block allocation (64 KiB .. 4 MiB): must match exact 64 KiB base */
  if ((addr & 0xFFFFu) != 0) {
    free(p);
    return;
  }

  HphlMemBucket* bk = &hphl_mem_buckets[b];
  hphl_mem_spin_lock(&bk->lock);
  if (bk->free_count < hphl_pool_max_free[b]) {
    *(void**)p = bk->head;
    bk->head = p;
    bk->free_count++;
    hphl_mem_spin_unlock(&bk->lock);
    return;
  }
  hphl_mem_spin_unlock(&bk->lock);

  /* Cache full: release back to OS */
  hphl_page_unregister(key);
  hphl_os_free_64k(p, slot_sz);
}

void hphl_mem_poke_i32(void* p, int64_t off, int64_t v) {
  if (!p) return;
  int32_t x = (int32_t)v;
  memcpy((char*)p + off, &x, 4);
}

int64_t hphl_mem_peek_i32(void* p, int64_t off) {
  int32_t x = 0;
  if (p) memcpy(&x, (const char*)p + off, 4);
  return (int64_t)x;
}

void hphl_mem_poke_u32(void* p, int64_t off, int64_t v) {
  if (!p) return;
  uint32_t x = (uint32_t)v;
  memcpy((char*)p + off, &x, 4);
}

int64_t hphl_mem_peek_u32(void* p, int64_t off) {
  uint32_t x = 0;
  if (p) memcpy(&x, (const char*)p + off, 4);
  return (int64_t)x;
}

void hphl_mem_poke_i64(void* p, int64_t off, int64_t v) {
  if (!p) return;
  memcpy((char*)p + off, &v, 8);
}

int64_t hphl_mem_peek_i64(void* p, int64_t off) {
  int64_t x = 0;
  if (p) memcpy(&x, (const char*)p + off, 8);
  return x;
}

void hphl_mem_poke_ptr(void* p, int64_t off, void* v) {
  if (!p) return;
  memcpy((char*)p + off, &v, sizeof(void*));
}

void* hphl_mem_peek_ptr(void* p, int64_t off) {
  void* x = NULL;
  if (p) memcpy(&x, (const char*)p + off, sizeof(void*));
  return x;
}

// Lê uma C string NUL-terminada em (p, off) e devolve uma string HP-HL
// própria (cópia). `mem_peek_ptr` devolve o ponteiro cru, que não pode ser
// atribuído a `string`; e mesmo que pudesse, o buffer de origem é
// `mem_alloc` e seria liberado. Strings do HP-HL vivem em hphl_str_alloc.
char* hphl_mem_peek_str(void* p, int64_t off) {
  const char* s = (p ? (const char*)p + off : NULL);
  if (!s) s = "";
  size_t len = strlen(s);
  char* out = (char*)hphl_str_alloc(len + 1);
  if (!out) return NULL;
  memcpy(out, s, len);
  out[len] = 0;
  return out;
}

void hphl_mem_poke_f32(void* p, int64_t off, double v) {
  if (!p) return;
  float x = (float)v;
  memcpy((char*)p + off, &x, 4);
}

double hphl_mem_peek_f32(void* p, int64_t off) {
  float x = 0.0f;
  if (p) memcpy(&x, (const char*)p + off, 4);
  return (double)x;
}

void hphl_mem_poke_f64(void* p, int64_t off, double v) {
  if (!p) return;
  memcpy((char*)p + off, &v, 8);
}

double hphl_mem_peek_f64(void* p, int64_t off) {
  double x = 0.0;
  if (p) memcpy(&x, (const char*)p + off, 8);
  return x;
}

/* u8: byte cru. Bit-packing de snapshot precisa disso — sem u8 nao ha
 * como ler/escrever um byte sem arrastar 4 bytes vizinhos (peek_u32 no
 * offset errado le bytes da frente e de tras, e o poke_u32 no fim do
 * buffer estoura). */
void hphl_mem_poke_u8(void* p, int64_t off, int64_t v) {
  if (!p) return;
  unsigned char x = (unsigned char)(v & 0xFF);
  memcpy((char*)p + off, &x, 1);
}

int64_t hphl_mem_peek_u8(void* p, int64_t off) {
  unsigned char x = 0;
  if (p) memcpy(&x, (const char*)p + off, 1);
  return (int64_t)x;
}

void hphl_mem_copy(void* dst, void* src, int64_t n) {
  if (!dst || !src || n <= 0) return;
  memcpy(dst, src, (size_t)n);
}

void hphl_mem_copy_off(void* dst, int64_t dstOff, void* src, int64_t srcOff,
                       int64_t n) {
  if (!dst || !src || n <= 0 || dstOff < 0 || srcOff < 0) return;
  memcpy((char*)dst + dstOff, (const char*)src + srcOff, (size_t)n);
}

void hphl_mem_fill(void* dst, int64_t byteVal, int64_t n) {
  if (!dst || n <= 0) return;
  memset(dst, (int)(byteVal & 0xFF), (size_t)n);
}

/* mem_zero(dst, n): zera n bytes a partir de dst (assinatura sem ambiguidade
 * de offset, ao contrario de mem_fill(dst, byteVal, n)). */
void hphl_mem_zero(void* dst, int64_t n) {
  if (!dst || n <= 0) return;
  memset(dst, 0, (size_t)n);
}

/* RT-005: Acessos volatile para MMIO / registradores de hardware e barreira de memória */
void hphl_mem_poke_volatile_u8(void* p, int64_t off, int64_t v) {
  if (!p) return;
  *(volatile uint8_t*)((char*)p + off) = (uint8_t)v;
}

int64_t hphl_mem_peek_volatile_u8(void* p, int64_t off) {
  if (!p) return 0;
  return (int64_t)(*(volatile uint8_t*)((const char*)p + off));
}

void hphl_mem_poke_volatile_u16(void* p, int64_t off, int64_t v) {
  if (!p) return;
  *(volatile uint16_t*)((char*)p + off) = (uint16_t)v;
}

int64_t hphl_mem_peek_volatile_u16(void* p, int64_t off) {
  if (!p) return 0;
  return (int64_t)(*(volatile uint16_t*)((const char*)p + off));
}

void hphl_mem_poke_volatile_u32(void* p, int64_t off, int64_t v) {
  if (!p) return;
  *(volatile uint32_t*)((char*)p + off) = (uint32_t)v;
}

int64_t hphl_mem_peek_volatile_u32(void* p, int64_t off) {
  if (!p) return 0;
  return (int64_t)(*(volatile uint32_t*)((const char*)p + off));
}

void hphl_mem_poke_volatile_u64(void* p, int64_t off, int64_t v) {
  if (!p) return;
  *(volatile uint64_t*)((char*)p + off) = (uint64_t)v;
}

int64_t hphl_mem_peek_volatile_u64(void* p, int64_t off) {
  if (!p) return 0;
  return (int64_t)(*(volatile uint64_t*)((const char*)p + off));
}

void hphl_mem_barrier(void) {
#if defined(__GNUC__) || defined(__clang__)
  __sync_synchronize();
#else
  MemoryBarrier();
#endif
}
