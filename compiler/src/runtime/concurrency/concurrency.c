/* ---------------------------------------------------------------------------
 * `lock (obj) { ... }` (spec Â§10, M2): spinlocks em faixas (striped locks).
 * 64 locks globais, escolhidos pelo hash do endereÃ§o do objeto (alinhado a
 * 16 â†’ shift de 4) â€” exclusÃ£o por-objeto aproximada: colisÃµes vÃ£o para a
 * mesma faixa (sobre-serializaÃ§Ã£o, nunca incorreÃ§Ã£o). O mesmo objeto mapeia
 * sempre para a mesma faixa; aninhamento Ã© vetado na semÃ¢ntica.
 * ------------------------------------------------------------------------- */
#ifndef _WIN32
#include <pthread.h>  /* M_RV1 F11 / v2 RT-V2-003: POSIX threads/sync */
#include <sched.h>    /* M_RV1 F7: sched_yield no spin-wait POSIX */
#include <unistd.h>   /* sysconf(_SC_NPROCESSORS_ONLN) */
#include <time.h>     /* nanosleep */
#endif
#if defined(__x86_64__) || defined(__i386__)
#include <emmintrin.h>  /* M_RV1 F7: _mm_pause no spin-wait x86 */
#endif

/* =========================================================================
 * v2 RT-V2-003: Camada OS fina (Windows + POSIX/Linux/macOS paridade total)
 * ========================================================================= */
#ifdef _WIN32
typedef CRITICAL_SECTION   HphlOsMutex;
typedef CONDITION_VARIABLE HphlOsCond;
typedef HANDLE             HphlOsThread;
typedef DWORD              HphlOsTlsKey;
#define HPHL_OS_TLS_INVALID TLS_OUT_OF_INDEXES

static inline void hphl_os_mutex_init(HphlOsMutex* m, unsigned spin) {
  InitializeCriticalSectionAndSpinCount(m, (DWORD)spin);
}
static inline void hphl_os_mutex_destroy(HphlOsMutex* m) { DeleteCriticalSection(m); }
static inline void hphl_os_mutex_lock(HphlOsMutex* m)    { EnterCriticalSection(m); }
static inline void hphl_os_mutex_unlock(HphlOsMutex* m)  { LeaveCriticalSection(m); }

static inline void hphl_os_cond_init(HphlOsCond* c)                    { InitializeConditionVariable(c); }
static inline void hphl_os_cond_destroy(HphlOsCond* c)                 { (void)c; }
static inline void hphl_os_cond_wait(HphlOsCond* c, HphlOsMutex* m)    { SleepConditionVariableCS(c, m, INFINITE); }
static inline void hphl_os_cond_signal(HphlOsCond* c)                  { WakeConditionVariable(c); }
static inline void hphl_os_cond_broadcast(HphlOsCond* c)               { WakeAllConditionVariable(c); }

static inline HphlOsTlsKey hphl_os_tls_alloc(void)               { return TlsAlloc(); }
static inline void* hphl_os_tls_get(HphlOsTlsKey k)              { return TlsGetValue(k); }
static inline void  hphl_os_tls_set(HphlOsTlsKey k, void* v)     { TlsSetValue(k, v); }

static inline int hphl_os_cpu_count(void) {
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  return (int)si.dwNumberOfProcessors;
}
#else
typedef pthread_mutex_t HphlOsMutex;
typedef pthread_cond_t  HphlOsCond;
typedef pthread_t       HphlOsThread;
typedef pthread_key_t   HphlOsTlsKey;
#define HPHL_OS_TLS_INVALID ((pthread_key_t)-1)

static inline void hphl_os_mutex_init(HphlOsMutex* m, unsigned spin) {
  (void)spin;
  pthread_mutex_init(m, NULL);
}
static inline void hphl_os_mutex_destroy(HphlOsMutex* m) { pthread_mutex_destroy(m); }
static inline void hphl_os_mutex_lock(HphlOsMutex* m)    { pthread_mutex_lock(m); }
static inline void hphl_os_mutex_unlock(HphlOsMutex* m)  { pthread_mutex_unlock(m); }

static inline void hphl_os_cond_init(HphlOsCond* c)                    { pthread_cond_init(c, NULL); }
static inline void hphl_os_cond_destroy(HphlOsCond* c)                 { pthread_cond_destroy(c); }
static inline void hphl_os_cond_wait(HphlOsCond* c, HphlOsMutex* m)    { pthread_cond_wait(c, m); }
static inline void hphl_os_cond_signal(HphlOsCond* c)                  { pthread_cond_signal(c); }
static inline void hphl_os_cond_broadcast(HphlOsCond* c)               { pthread_cond_broadcast(c); }

static inline HphlOsTlsKey hphl_os_tls_alloc(void) {
  pthread_key_t k = HPHL_OS_TLS_INVALID;
  pthread_key_create(&k, NULL);
  return k;
}
static inline void* hphl_os_tls_get(HphlOsTlsKey k)              { return pthread_getspecific(k); }
static inline void  hphl_os_tls_set(HphlOsTlsKey k, void* v)     { pthread_setspecific(k, v); }

static inline int hphl_os_cpu_count(void) {
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  return n > 0 ? (int)n : 2;
}
#endif

#define HPHL_NLOCKS 64
static volatile unsigned char hphl_locks[HPHL_NLOCKS];

/* F2.5 / BIN-001: registro de threads do depurador via hook desacoplado */
static void hphl_concurrency_telemetry_impl(int* workers, unsigned long long* tid, const void** tfn, int* pending) {
  if (workers) *workers = hphl_active_worker_pool_size();
  if (tid)     *tid     = hphl_current_task_id();
  if (tfn)     *tfn     = hphl_current_task_fn();
  if (pending) *pending = hphl_pending_task_count();
}

static unsigned hphl_lock_slot(const void* obj) {
  return ((unsigned)((uintptr_t)obj >> 4)) & (HPHL_NLOCKS - 1);
}

void hphl_lock_begin(void* obj) {
  volatile unsigned char* L = &hphl_locks[hphl_lock_slot(obj)];
  while (__sync_lock_test_and_set(L, 1)) {
    /* M_RV1 F7 + GC-002: hint de pausa + safepoint poll evita deadlock se
     * o detentor do lock disparar STW GC enquanto esta thread gira aqui. */
    hphl_gc_safepoint_poll();
#if defined(__x86_64__) || defined(__i386__)
    while (*L) { _mm_pause(); hphl_gc_safepoint_poll(); }
#elif defined(_WIN32)
    while (*L) { YieldProcessor(); hphl_gc_safepoint_poll(); }
#else
    while (*L) { sched_yield(); hphl_gc_safepoint_poll(); }
#endif
  }
  __sync_synchronize();
}

void hphl_lock_end(void* obj) {
  volatile unsigned char* L = &hphl_locks[hphl_lock_slot(obj)];
  __sync_synchronize();
  __sync_lock_release(L);
}

/* ---------------------------------------------------------------------------
 * `spawn task { ... }` / `parallel { ... }` / `task<T> t = spawn { ... }`
 * (spec Â§10, M2, v0.22.6) â€” scheduler com POOL de workers. Em vez de uma
 * thread OS por tarefa, hÃ¡ W workers fixos (min(nproc, 8), >= 2) criados sob
 * demanda no primeiro spawn, disputando uma FILA ÃšNICA de tarefas â€” a forma
 * fixa do "work stealing": as partes paralelas sÃ£o tiradas da fila por
 * qualquer worker livre. Nenhuma espera para `spawn` ("fire and forget"),
 * barreira em `parallel` / no fim de Main (`hphl_join_tasks` drena a fila) e
 * espera individual em `t.Wait()`/`await` (hphl_wait_task).
 *
 * A funÃ§Ã£o da tarefa recebe (env, res): env = bloco com os valores das
 * capturas (alocado pelo cÃ³digo gerado e liberado ao fim da funÃ§Ã£o) e res =
 * ponteiro para o slot de resultado da tarefa (payload em atÃ© 8 bytes escrito
 * pelo `return` do corpo; lido por hphl_wait_task).
 *
 * "Work stealing" no Wait: se a tarefa esperada ainda estÃ¡ NA FILA (nenhum
 * worker a pegou), o prÃ³prio esperador (worker ou Main) a executa INLINE â€”
 * evita o deadlock clÃ¡ssico de N workers todos bloqueados aguardando tarefas
 * que sÃ³ a fila poderia rodar.
 *
 * `Wait()` reusa o join do fim de Main: nÃ£o hÃ¡ evento por tarefa â€” um Ãºnico
 * CONDITION_VARIABLE `hphl_q_finished` Ã© sinalizado a cada tÃ©rmino e os
 * esperadores bloqueiam nele verificando `t->done` sob o lock (sem syscall
 * jÃ¡ concluÃ­das; multi-use: `t.Wait()` repetido devolve o payload direto).
 * A propriedade dos `HphlTask` Ã© a lista `hphl_all` (SPSC por spawn): o join
 * percorre a lista e libera cada registro exatamente UMA vez â€” inclusive os
 * que o Wait roubou da fila (eles saem do ring e nÃ£o apareceriam na varredura).
 *
 * NOTA threadlocal: com o pool, o bloco `threadlocal` pertence Ã  WORKER (nÃ£o
 * Ã  tarefa) â€” duas tarefas na mesma worker compartilham o slot. O teste
 * determinÃ­stico zera o slot ao sair de cada tarefa.
 * ------------------------------------------------------------------------ */
#define HPHL_MAX_TASKS_DEFAULT 512
#define HPHL_MIN_WORKERS 2
#define HPHL_MAX_WORKERS 128

typedef struct HphlRegion HphlRegion;

typedef struct HphlTask {
  void (*fn)(void* env, void* res); /* função da tarefa */
  void* env;                        /* capturas (GC-gerenciado ou malloc legado) */
  long long result;                 /* payload (escrito via res) */
  struct HphlTask* active_prev;     /* lista ativa (enquanto !done; raiz GC) */
  struct HphlTask* active_next;
  HphlRegion* region;               /* região do bloco `parallel` que a criou */
  unsigned long long task_id;       /* ID monotônico da tarefa (v2.2 crash telemetry) */
  int running;                      /* 1: em worker; 0: na fila */
  int done;                         /* 1 após término */
  volatile int cancel;              /* t.Cancel() (v0.23.0): sinal cooperativo */
} HphlTask;

static volatile unsigned long long hphl_next_task_id = 0;

/* ---------------------------------------------------------------------------
 * `parallel { }` / `parallel foreach` ANINHADOS (v0.22.7): barreira POR REGIAO.
 * O pool de workers permite tarefas dentro de tarefas; a barreira precisa
 * escopar: cada bloco abre uma REGIAO (`HphlRegion { count, cv }`) e o join
 * espera so o contador DAQUELA regiao. Enquanto espera, o join ROUBOU tarefas
 * da fila e as executa inline (mesmo esquema do Wait): nenhum executor dorme
 * com a fila nao-vazia â€” sem deadlock com todos os workers bloqueados. Todo
 * spawn feito dentro da regiao (inclusive aninhado) incrementa o contador; o
 * termino o decrementa e sinaliza a cv. A regiao volta ao POOL quando o join
 * retorna (count==0 => nenhuma tarefa viva a referencia) â€” reuso seguro,
 * nunca dois blocos no mesmo slot. Profundidade por executor (TLS): o bloco
 * corrente de um worker nao se mistura com o de outro.
 * ------------------------------------------------------------------------ */
#define HPHL_MAX_REGIONS 512
#define HPHL_MAX_REGION_DEPTH 32

typedef struct HphlRegionTLS HphlRegionTLS;

struct HphlRegion {
  int count;        /* tarefas da regiao ainda nao concluidas */
  HphlOsCond cv;    /* join espera aqui (contador sob hphl_q_cs) */
  int cv_inited;
};

struct HphlRegionTLS {
  HphlRegion* stack[HPHL_MAX_REGION_DEPTH];
  int depth;               /* -1: fora de qualquer bloco */
};

static HphlRegion hphl_region_pool[HPHL_MAX_REGIONS];
static int hphl_region_free[HPHL_MAX_REGIONS]; /* pilha LIFO de indices */
static int hphl_region_free_top = -1;          /* sob hphl_q_cs */

/* TLS do executor cross-platform (Windows TlsAlloc / POSIX pthread_key) */
static volatile unsigned char hphl_region_tls_mutex = 0;
static volatile int hphl_region_tls_ready = 0;
static HphlOsTlsKey hphl_region_tls_index = HPHL_OS_TLS_INVALID;

static HphlRegionTLS* hphl_region_tls(void) {
  if (!__atomic_load_n(&hphl_region_tls_ready, __ATOMIC_ACQUIRE)) {
    while (__sync_lock_test_and_set(&hphl_region_tls_mutex, 1)) {
      while (hphl_region_tls_mutex) {}
    }
    if (!hphl_region_tls_ready) {
      hphl_region_tls_index = hphl_os_tls_alloc();
      __atomic_store_n(&hphl_region_tls_ready, 1, __ATOMIC_RELEASE);
    }
    __sync_lock_release(&hphl_region_tls_mutex);
  }
  HphlRegionTLS* t = (HphlRegionTLS*)hphl_os_tls_get(hphl_region_tls_index);
  if (!t) {
    t = (HphlRegionTLS*)calloc(1, sizeof(HphlRegionTLS));
    if (!t) {
      fprintf(stderr, "hphl: out of memory em regiao parallel\n");
      exit(1);
    }
    t->depth = -1;
    hphl_os_tls_set(hphl_region_tls_index, t);
  }
  return t;
}

static void hphl_region_pool_init(void) {
  if (hphl_region_free_top >= 0) return;
  for (int i = 0; i < HPHL_MAX_REGIONS; i++) {
    hphl_region_free[HPHL_MAX_REGIONS - 1 - i] = i;
    if (!hphl_region_pool[i].cv_inited) {
      hphl_os_cond_init(&hphl_region_pool[i].cv);
      hphl_region_pool[i].cv_inited = 1;
    }
  }
  hphl_region_free_top = HPHL_MAX_REGIONS - 1;
}

static HphlTask** hphl_queue;   /* fila unica de pendentes (ring); realocado on demand */
static int hphl_q_cap;          /* capacidade atual da fila (cresce com hphl_q_grow) */
static int hphl_q_head = 0, hphl_q_tail = 0, hphl_q_count = 0;
static int hphl_pending = 0;                 /* na fila + rodando */
static HphlOsMutex hphl_q_cs;
static HphlOsCond  hphl_q_work;     /* worker: fila nao vazia */
static HphlOsCond  hphl_q_finished; /* wait: alguma tarefa terminou */
static HphlOsCond  hphl_q_drained;  /* join: fila vazia (barreira) */
static HphlOsThread hphl_workers[HPHL_MAX_WORKERS];
static int hphl_pool_size = 0;
static volatile int hphl_pool_ready = 0;
static volatile unsigned char hphl_boot_mutex = 0; /* inicializa o pool 1x */
static HphlTask* hphl_active_head = NULL; /* tarefas ativas (!done): raízes GC + sem leak pós-conclusão */
static volatile long hphl_deque_total_work = 0;
static volatile long hphl_sleeping_workers = 0;

static inline void hphl_active_link(HphlTask* t) {
  t->active_prev = NULL;
  t->active_next = hphl_active_head;
  if (hphl_active_head) hphl_active_head->active_prev = t;
  hphl_active_head = t;
}

static inline void hphl_active_unlink(HphlTask* t) {
  if (t->active_prev) t->active_prev->active_next = t->active_next;
  else if (hphl_active_head == t) hphl_active_head = t->active_next;
  if (t->active_next) t->active_next->active_prev = t->active_prev;
  t->active_prev = NULL;
  t->active_next = NULL;
}

void hphl_concurrency_scan_roots(int (*visit)(void*, void*), void* ud) {
  if (hphl_pool_size <= 0) return;
  hphl_os_mutex_lock(&hphl_q_cs);
  for (HphlTask* t = hphl_active_head; t; t = t->active_next) {
    visit((void*)t, ud);
    if (t->env) visit(t->env, ud);
  }
  hphl_os_mutex_unlock(&hphl_q_cs);
}

/* TLS do executor: tarefa corrente (Task.IsCancelled). */
static volatile unsigned char hphl_task_tls_mutex = 0;
static volatile int hphl_task_tls_ready = 0;
static HphlOsTlsKey hphl_task_tls_index = HPHL_OS_TLS_INVALID;

static HphlTask** hphl_task_self_slot(void) {
  if (!__atomic_load_n(&hphl_task_tls_ready, __ATOMIC_ACQUIRE)) {
    while (__sync_lock_test_and_set(&hphl_task_tls_mutex, 1)) {
      while (hphl_task_tls_mutex) {}
    }
    if (!hphl_task_tls_ready) {
      hphl_task_tls_index = hphl_os_tls_alloc();
      __atomic_store_n(&hphl_task_tls_ready, 1, __ATOMIC_RELEASE);
    }
    __sync_lock_release(&hphl_task_tls_mutex);
  }
  HphlTask** p = (HphlTask**)hphl_os_tls_get(hphl_task_tls_index);
  if (!p) {
    p = (HphlTask**)malloc(sizeof(HphlTask*));
    if (p) {
      *p = NULL;
      hphl_os_tls_set(hphl_task_tls_index, p);
    }
  }
  return p;
}

static void hphl_task_run(HphlTask* t) {
  HphlTask** self_slot = hphl_task_self_slot();
  HphlTask* prev_self = self_slot ? *self_slot : NULL;
  if (self_slot) *self_slot = t; /* Task.IsCancelled dentro do corpo */
  t->fn(t->env, &t->result);
  if (self_slot) *self_slot = prev_self;
  void* env_to_free = t->env;
  hphl_os_mutex_lock(&hphl_q_cs);
  t->env = NULL;
  __atomic_store_n(&t->done, 1, __ATOMIC_RELEASE);
  hphl_active_unlink(t);
  if (t->region) {
    t->region->count--; /* região do bloco `parallel` que a criou */
    if (t->region->count == 0)
      hphl_os_cond_broadcast(&t->region->cv);
  }
  hphl_pending--;
  if (hphl_pending == 0) hphl_os_cond_broadcast(&hphl_q_drained);
  hphl_os_cond_broadcast(&hphl_q_finished);
  hphl_os_mutex_unlock(&hphl_q_cs);
  if (env_to_free && !hphl_gc_is_managed(env_to_free)) {
    free(env_to_free);
  }
}

/* =========================================================================
 * v2 RT-V2-003: Chase-Lev Lock-Free Work-Stealing Deque real (Lê et al. 2013)
 * - Owner faz push/pop em LIFO sem locks (apenas fence/CAS no último item).
 * - Thieves roubam da base (top) em FIFO via CAS atômico, 100% lock-free.
 * - Crescimento dinâmico por potência de 2 mantendo cadeia `prev` segura para
 *   leituras concorrentes de ladrões.
 * - Padding de 64B entre top/bottom elimina false sharing entre cores.
 * ========================================================================= */
#define HPHL_LOCAL_DEQUE_INIT_CAP 2048

typedef struct HphlChaseLevBuf {
  int64_t cap;
  struct HphlChaseLevBuf* prev;
  HphlTask* items[];
} HphlChaseLevBuf;

typedef struct HphlWorkerDeque {
  _Alignas(64) int64_t top;
  _Alignas(64) int64_t bottom;
  _Alignas(64) HphlChaseLevBuf* buf;
} HphlWorkerDeque;

static HphlWorkerDeque hphl_worker_deques[HPHL_MAX_WORKERS];
static HPHL_THREAD_LOCAL int hphl_worker_id = -1;

static HphlChaseLevBuf* hphl_cl_buf_new(int64_t cap, HphlChaseLevBuf* prev) {
  HphlChaseLevBuf* b = (HphlChaseLevBuf*)calloc(1, sizeof(HphlChaseLevBuf) + (size_t)cap * sizeof(HphlTask*));
  if (!b) {
    fprintf(stderr, "hphl: out of memory em chase-lev deque (cap=%lld)\n", (long long)cap);
    exit(1);
  }
  b->cap = cap;
  b->prev = prev;
  return b;
}

static void hphl_deque_init(HphlWorkerDeque* q) {
  __atomic_store_n(&q->top, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&q->bottom, 0, __ATOMIC_RELAXED);
  __atomic_store_n(&q->buf, hphl_cl_buf_new(HPHL_LOCAL_DEQUE_INIT_CAP, NULL), __ATOMIC_RELEASE);
}

static int hphl_deque_push(HphlWorkerDeque* q, HphlTask* t) {
  int64_t b = __atomic_load_n(&q->bottom, __ATOMIC_RELAXED);
  int64_t top = __atomic_load_n(&q->top, __ATOMIC_ACQUIRE);
  HphlChaseLevBuf* buf = __atomic_load_n(&q->buf, __ATOMIC_RELAXED);
  if (b - top >= buf->cap - 1) {
    int64_t new_cap = buf->cap * 2;
    HphlChaseLevBuf* nbuf = hphl_cl_buf_new(new_cap, buf);
    int64_t old_mask = buf->cap - 1;
    int64_t new_mask = new_cap - 1;
    for (int64_t i = top; i < b; i++) {
      HphlTask* item = __atomic_load_n(&buf->items[i & old_mask], __ATOMIC_RELAXED);
      __atomic_store_n(&nbuf->items[i & new_mask], item, __ATOMIC_RELAXED);
    }
    __atomic_store_n(&q->buf, nbuf, __ATOMIC_RELEASE);
    buf = nbuf;
  }
  __atomic_store_n(&buf->items[b & (buf->cap - 1)], t, __ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_RELEASE);
  __atomic_store_n(&q->bottom, b + 1, __ATOMIC_RELAXED);
  __atomic_fetch_add(&hphl_deque_total_work, 1, __ATOMIC_SEQ_CST);
  return 1;
}

static HphlTask* hphl_deque_pop_local(HphlWorkerDeque* q) {
  int64_t b = __atomic_load_n(&q->bottom, __ATOMIC_RELAXED) - 1;
  HphlChaseLevBuf* buf = __atomic_load_n(&q->buf, __ATOMIC_RELAXED);
  __atomic_store_n(&q->bottom, b, __ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  int64_t top = __atomic_load_n(&q->top, __ATOMIC_RELAXED);
  HphlTask* t = NULL;
  if (top <= b) {
    t = __atomic_load_n(&buf->items[b & (buf->cap - 1)], __ATOMIC_RELAXED);
    if (top == b) {
      /* Último elemento: arbitra com possíveis steals via CAS em top */
      int64_t expected = top;
      if (!__atomic_compare_exchange_n(&q->top, &expected, top + 1, 0,
                                       __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
        t = NULL;
      }
      __atomic_store_n(&q->bottom, b + 1, __ATOMIC_RELAXED);
    }
    if (t) {
      __atomic_fetch_sub(&hphl_deque_total_work, 1, __ATOMIC_ACQ_REL);
    }
  } else {
    __atomic_store_n(&q->bottom, b + 1, __ATOMIC_RELAXED);
  }
  return t;
}

static HphlTask* hphl_deque_steal(HphlWorkerDeque* q) {
  int64_t top = __atomic_load_n(&q->top, __ATOMIC_ACQUIRE);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  int64_t b = __atomic_load_n(&q->bottom, __ATOMIC_ACQUIRE);
  if (top < b) {
    HphlChaseLevBuf* buf = __atomic_load_n(&q->buf, __ATOMIC_ACQUIRE);
    HphlTask* t = __atomic_load_n(&buf->items[top & (buf->cap - 1)], __ATOMIC_RELAXED);
    int64_t expected = top;
    if (!__atomic_compare_exchange_n(&q->top, &expected, top + 1, 0,
                                     __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
      return NULL;
    }
    __atomic_fetch_sub(&hphl_deque_total_work, 1, __ATOMIC_ACQ_REL);
    return t;
  }
  return NULL;
}

static int hphl_has_any_deque_work(void) {
  return __atomic_load_n(&hphl_deque_total_work, __ATOMIC_SEQ_CST) > 0;
}

static HphlTask* hphl_steal_or_pop_any(int wid) {
  HphlTask* t = NULL;
  int psize = __atomic_load_n(&hphl_pool_size, __ATOMIC_ACQUIRE);
  if (wid >= 0 && wid < psize) {
    t = hphl_deque_pop_local(&hphl_worker_deques[wid]);
    if (t) return t;
  }
  if (__atomic_load_n(&hphl_q_count, __ATOMIC_ACQUIRE) > 0) {
    hphl_os_mutex_lock(&hphl_q_cs);
    if (hphl_q_count > 0) {
      t = hphl_queue[hphl_q_head];
      hphl_queue[hphl_q_head] = NULL;
      hphl_q_head = (hphl_q_head + 1) % hphl_q_cap;
      __atomic_store_n(&hphl_q_count, hphl_q_count - 1, __ATOMIC_RELEASE);
    }
    hphl_os_mutex_unlock(&hphl_q_cs);
    if (t) return t;
  }
  if (psize > 0) {
    int start = (wid >= 0) ? wid : 0;
    for (int i = 0; i < psize; i++) {
      int victim = (start + i + 1) % psize;
      if (victim == wid) continue;
      t = hphl_deque_steal(&hphl_worker_deques[victim]);
      if (t) return t;
    }
  }
  return NULL;
}

#ifdef _WIN32
static DWORD WINAPI hphl_worker_proc(LPVOID param) {
#else
static void* hphl_worker_proc(void* param) {
#endif
  int wid = (int)(intptr_t)param;
  hphl_worker_id = wid;
  hphl_reserve_handler_stack(); /* Fase 1.4: workers também ganham garantia */
  for (;;) {
    HphlTask* t = hphl_steal_or_pop_any(wid);
    if (t) {
      t->running = 1;
      hphl_task_run(t);
      continue;
    }

    /* Sem trabalho: entra em sleep cooperativo com Dekker seq_cst em sleeping_workers.
     * HPHL_GC_IDLE: worker sem tarefa ativa nao tem roots GC na pilha -> pula stack scan! */
    hphl_gc_enter_idle();
    hphl_os_mutex_lock(&hphl_q_cs);
    __atomic_fetch_add(&hphl_sleeping_workers, 1, __ATOMIC_SEQ_CST);
    while (hphl_q_count == 0 && !hphl_has_any_deque_work()) {
      hphl_os_cond_wait(&hphl_q_work, &hphl_q_cs);
    }
    __atomic_fetch_sub(&hphl_sleeping_workers, 1, __ATOMIC_RELAXED);
    hphl_os_mutex_unlock(&hphl_q_cs);
    hphl_gc_leave_idle();
  }
#ifdef _WIN32
  return 0;
#else
  return NULL;
#endif
}

static void hphl_ensure_pool(void) {
  if (__atomic_load_n(&hphl_pool_ready, __ATOMIC_ACQUIRE)) return;
  while (__sync_lock_test_and_set(&hphl_boot_mutex, 1)) {
    while (hphl_boot_mutex) {}
  }
  if (!hphl_pool_ready) {
    hphl_gc_ext_root_scanner_hook = hphl_concurrency_scan_roots;
    hphl_telemetry_task_hook = hphl_concurrency_telemetry_impl;
    int w = hphl_os_cpu_count();
    int wmin = HPHL_MIN_WORKERS;
    const char* env = getenv("HPHL_WORKERS");
    if (env && env[0]) {
      char* end = NULL;
      long v = strtol(env, &end, 10);
      if (end != env && *end == '\0' && v > 0) {
        w = (int)v;
        wmin = 1;
      } else {
        fprintf(stderr, "hphl: HPHL_WORKERS inválida ('%s'); usando %d\n", env, w);
      }
    }
    if (w < wmin) w = wmin;
    if (w > HPHL_MAX_WORKERS) w = HPHL_MAX_WORKERS;
    if (env && env[0])
      fprintf(stderr, "hphl: pool com %d worker(s)\n", w);
    {
      int cap = HPHL_MAX_TASKS_DEFAULT;
      const char* ec = getenv("HPHL_MAX_TASKS");
      if (ec && ec[0]) {
        char* end = NULL;
        long v = strtol(ec, &end, 10);
        if (end != ec && *end == '\0' && v >= 16) {
          cap = (int)v;
        } else {
          fprintf(stderr, "hphl: HPHL_MAX_TASKS invalida ('%s'); usando %d\n", ec, cap);
        }
      }
      hphl_q_cap = cap;
      hphl_queue = (HphlTask**)calloc((size_t)hphl_q_cap, sizeof(HphlTask*));
      if (!hphl_queue) {
        fprintf(stderr, "hphl: out of memory em queue init (cap=%d)\n", hphl_q_cap);
        exit(1);
      }
    }
    hphl_os_mutex_init(&hphl_q_cs, 4000);
    hphl_os_cond_init(&hphl_q_work);
    hphl_os_cond_init(&hphl_q_finished);
    hphl_os_cond_init(&hphl_q_drained);
    for (int i = 0; i < w; i++) {
      hphl_deque_init(&hphl_worker_deques[i]);
    }
    __atomic_store_n(&hphl_pool_size, w, __ATOMIC_RELEASE);
    for (int i = 0; i < w; i++) {
#ifdef _WIN32
      hphl_workers[i] = CreateThread(NULL, 0, hphl_worker_proc, (LPVOID)(intptr_t)i, 0, NULL);
      if (!hphl_workers[i]) {
        fprintf(stderr, "hphl: falha ao criar a thread de worker\n");
        exit(1);
      }
      if (hphl_dbg_reg_thread_hook) {
        char wname[24];
        snprintf(wname, sizeof wname, "worker.%d", i);
        hphl_dbg_reg_thread_hook((unsigned long)GetThreadId(hphl_workers[i]), wname);
      }
#else
      if (pthread_create(&hphl_workers[i], NULL, hphl_worker_proc, (void*)(intptr_t)i) != 0) {
        fprintf(stderr, "hphl: falha ao criar a thread de worker\n");
        exit(1);
      }
#endif
    }
    __atomic_store_n(&hphl_pool_ready, 1, __ATOMIC_RELEASE);
  }
  __sync_lock_release(&hphl_boot_mutex);
}

/* enfileira a tarefa; %rax/retorno = HphlTask* (t.Wait()/await e join) */
void* hphl_spawn_task_ex(void (*fn)(void* env, void* res), void* env) {
  hphl_ensure_pool();
  HphlTask* t = (HphlTask*)hphl_shared_alloc(sizeof(HphlTask));
  if (!t) {
    fprintf(stderr, "hphl: out of memory em spawn_task\n");
    exit(1);
  }
  t->fn = fn;
  t->env = env;
  t->result = 0;
  t->active_prev = NULL;
  t->active_next = NULL;
  t->task_id = __sync_add_and_fetch(&hphl_next_task_id, 1);
  t->running = 0;
  t->done = 0;
  t->cancel = 0;

  int wid = hphl_worker_id;
  int psize = __atomic_load_n(&hphl_pool_size, __ATOMIC_ACQUIRE);
  HphlRegionTLS* e = hphl_region_tls();
  t->region = e->depth >= 0 ? e->stack[e->depth] : NULL;

  hphl_os_mutex_lock(&hphl_q_cs);
  if (t->region) t->region->count++;
  hphl_active_link(t);
  hphl_pending++;
  if (wid >= 0 && wid < psize) {
    hphl_os_mutex_unlock(&hphl_q_cs);
    hphl_deque_push(&hphl_worker_deques[wid], t);
    /* Dekker seq_cst: só adquire lock para Wake se houver worker dormindo! */
    if (__atomic_load_n(&hphl_sleeping_workers, __ATOMIC_SEQ_CST) > 0) {
      hphl_os_mutex_lock(&hphl_q_cs);
      hphl_os_cond_signal(&hphl_q_work);
      hphl_os_mutex_unlock(&hphl_q_cs);
    }
  } else {
    if (hphl_q_count >= hphl_q_cap) {
      int newCap = hphl_q_cap * 2;
      HphlTask** nb = (HphlTask**)calloc((size_t)newCap, sizeof(HphlTask*));
      if (!nb) {
        fprintf(stderr, "hphl: out of memory em queue grow (cap=%d)\n", newCap);
        exit(1);
      }
      for (int i = 0; i < hphl_q_count; i++) {
        nb[i] = hphl_queue[(hphl_q_head + i) % hphl_q_cap];
      }
      free(hphl_queue);
      hphl_queue = nb;
      hphl_q_cap = newCap;
      hphl_q_head = 0;
      hphl_q_tail = hphl_q_count;
    }
    hphl_queue[hphl_q_tail] = t;
    hphl_q_tail = (hphl_q_tail + 1) % hphl_q_cap;
    __atomic_store_n(&hphl_q_count, hphl_q_count + 1, __ATOMIC_RELEASE);
    hphl_os_cond_signal(&hphl_q_work);
    hphl_os_mutex_unlock(&hphl_q_cs);
  }
  return t;
}

/* Cria uma tarefa assíncrona desacoplada de CPU (IOCP / io_uring event-driven). */
void* hphl_task_create_async(void) {
  hphl_ensure_pool();
  HphlTask* t = (HphlTask*)hphl_shared_alloc(sizeof(HphlTask));
  if (!t) {
    fprintf(stderr, "hphl: out of memory em task_create_async\n");
    exit(1);
  }
  t->fn = NULL;
  t->env = NULL;
  t->result = 0;
  t->active_prev = NULL;
  t->active_next = NULL;
  t->task_id = __sync_add_and_fetch(&hphl_next_task_id, 1);
  t->running = 1;
  t->done = 0;
  t->cancel = 0;
  hphl_os_mutex_lock(&hphl_q_cs);
  {
    HphlRegionTLS* e = hphl_region_tls();
    t->region = e->depth >= 0 ? e->stack[e->depth] : NULL;
  }
  if (t->region) t->region->count++;
  hphl_active_link(t);
  hphl_pending++;
  hphl_os_mutex_unlock(&hphl_q_cs);
  return t;
}

void hphl_task_complete_async(void* task, int64_t result) {
  if (!task) return;
  HphlTask* t = (HphlTask*)task;
  hphl_os_mutex_lock(&hphl_q_cs);
  if (!t->done) {
    t->result = (long long)result;
    __atomic_store_n(&t->done, 1, __ATOMIC_RELEASE);
    hphl_active_unlink(t);
    if (t->region) {
      t->region->count--;
      if (t->region->count == 0)
        hphl_os_cond_broadcast(&t->region->cv);
    }
    hphl_pending--;
    if (hphl_pending == 0) hphl_os_cond_broadcast(&hphl_q_drained);
    hphl_os_cond_broadcast(&hphl_q_finished);
  }
  hphl_os_mutex_unlock(&hphl_q_cs);
}

void hphl_cancel_task(void* t) {
  if (!t) return;
  __sync_lock_test_and_set(&((HphlTask*)t)->cancel, 1);
}

long long hphl_task_iscancelled(void) {
  HphlTask** slot = hphl_task_self_slot();
  HphlTask* cur = slot ? *slot : NULL;
  return cur && cur->cancel;
}

long long hphl_worker_count(void) {
  hphl_ensure_pool();
  return hphl_pool_size;
}

int hphl_current_worker_id(void) {
  return hphl_worker_id;
}

int hphl_active_worker_pool_size(void) {
  return hphl_pool_size;
}

unsigned long long hphl_current_task_id(void) {
  if (!__atomic_load_n(&hphl_task_tls_ready, __ATOMIC_ACQUIRE)) return 0;
  HphlTask** slot = (HphlTask**)hphl_os_tls_get(hphl_task_tls_index);
  HphlTask* cur = slot ? *slot : NULL;
  return cur ? cur->task_id : 0;
}

const void* hphl_current_task_fn(void) {
  if (!__atomic_load_n(&hphl_task_tls_ready, __ATOMIC_ACQUIRE)) return NULL;
  HphlTask** slot = (HphlTask**)hphl_os_tls_get(hphl_task_tls_index);
  HphlTask* cur = slot ? *slot : NULL;
  return cur ? (const void*)cur->fn : NULL;
}

int hphl_pending_task_count(void) {
  return hphl_pending;
}

/* aguarda e devolve o payload da tarefa (t.Wait() / await).
 * RT-V2-003: work-stealing cooperativo lock-free — enquanto !t->done, ajuda a
 * executar tarefas pendentes da deque local / fila global / steals antes de
 * dormir em hphl_q_finished (impossível dar deadlock com workers aninhados!). */
long long hphl_wait_task(HphlTask* t) {
  if (__atomic_load_n(&t->done, __ATOMIC_ACQUIRE)) return t->result;
  int wid = hphl_worker_id;
  for (;;) {
    if (__atomic_load_n(&t->done, __ATOMIC_ACQUIRE)) return t->result;
    HphlTask* work = hphl_steal_or_pop_any(wid);
    if (work) {
      work->running = 1;
      hphl_task_run(work);
      continue;
    }
    hphl_gc_enter_native();
    hphl_os_mutex_lock(&hphl_q_cs);
    while (!__atomic_load_n(&t->done, __ATOMIC_ACQUIRE) &&
           hphl_q_count == 0 && !hphl_has_any_deque_work()) {
      hphl_os_cond_wait(&hphl_q_finished, &hphl_q_cs);
    }
    int is_done = __atomic_load_n(&t->done, __ATOMIC_ACQUIRE);
    hphl_os_mutex_unlock(&hphl_q_cs);
    hphl_gc_leave_native();
    if (is_done) return t->result;
  }
}

/* barreira: espera a fila esvaziar (nenhuma tarefa pendente/rodando) */
void hphl_join_tasks(void) {
  hphl_ensure_pool();
  hphl_gc_enter_native();
  hphl_os_mutex_lock(&hphl_q_cs);
  while (hphl_pending > 0)
    hphl_os_cond_wait(&hphl_q_drained, &hphl_q_cs);
  hphl_active_head = NULL;
  hphl_q_head = 0;
  hphl_q_tail = 0;
  hphl_q_count = 0;
  hphl_os_mutex_unlock(&hphl_q_cs);
  hphl_gc_leave_native();
}

void hphl_region_begin(void) {
  hphl_ensure_pool();
  HphlRegionTLS* e = hphl_region_tls();
  if (e->depth + 1 >= HPHL_MAX_REGION_DEPTH) {
    fprintf(stderr, "hphl: profundidade de 'parallel' aninhado excede %d\n",
            HPHL_MAX_REGION_DEPTH);
    exit(1);
  }
  hphl_os_mutex_lock(&hphl_q_cs);
  hphl_region_pool_init();
  if (hphl_region_free_top < 0) {
    fprintf(stderr, "hphl: regioes de 'parallel' esgotadas (pool de %d)\n",
            HPHL_MAX_REGIONS);
    exit(1);
  }
  HphlRegion* r =
      &hphl_region_pool[hphl_region_free[hphl_region_free_top--]];
  hphl_os_mutex_unlock(&hphl_q_cs);
  r->count = 0;
  e->stack[++e->depth] = r;
}

void hphl_region_join(void) {
  HphlRegionTLS* e = hphl_region_tls();
  HphlRegion* r = e->stack[e->depth];
  int wid = hphl_worker_id;
  for (;;) {
    hphl_os_mutex_lock(&hphl_q_cs);
    if (r->count == 0) {
      hphl_os_mutex_unlock(&hphl_q_cs);
      break;
    }
    hphl_os_mutex_unlock(&hphl_q_cs);

    HphlTask* t = hphl_steal_or_pop_any(wid);
    if (t) {
      t->running = 1;
      hphl_task_run(t);
      continue;
    }

    hphl_gc_enter_native();
    hphl_os_mutex_lock(&hphl_q_cs);
    while (r->count > 0 && hphl_q_count == 0 && !hphl_has_any_deque_work()) {
      hphl_os_cond_wait(&r->cv, &hphl_q_cs);
    }
    int done = (r->count == 0);
    hphl_os_mutex_unlock(&hphl_q_cs);
    hphl_gc_leave_native();
    if (done) break;
  }
  e->depth--;
  hphl_os_mutex_lock(&hphl_q_cs);
  hphl_region_free[++hphl_region_free_top] = (int)(r - hphl_region_pool);
  hphl_os_mutex_unlock(&hphl_q_cs);
}

/* ---------------------------------------------------------------------------
 * `channel<T>` (spec Â§10, M2): comunicaÃ§Ã£o entre threads â€” fila circular de
 * capacidade fixa com slots de 8 bytes. `Send` bloqueia quando cheia e
 * `Receive` bloqueia quando vazia (CRITICAL_SECTION + CONDITION_VARIABLE).
 * O handle Ã© um ponteiro capturÃ¡vel por valor em spawns: as threads
 * compartilham o mesmo buffer com exclusÃ£o mÃºtua.
 * ------------------------------------------------------------------------ */
typedef struct {
  long long* buf; /* slots de 8 bytes (payload por valor) */
  long long capacity;
  long long head, tail, count;
  HphlOsMutex cs;
  HphlOsCond notFull, notEmpty;
} HphlChannel;

void* hphl_channel_new(long long cap) {
  HphlChannel* c = (HphlChannel*)calloc(1, sizeof(HphlChannel));
  if (!c) {
    fprintf(stderr, "hphl: out of memory em channel_new\n");
    exit(1);
  }
  c->capacity = cap;
  c->buf = (long long*)calloc((size_t)cap, sizeof(long long));
  if (!c->buf) {
    fprintf(stderr, "hphl: out of memory em channel_new\n");
    exit(1);
  }
  hphl_os_mutex_init(&c->cs, 4000);
  hphl_os_cond_init(&c->notFull);
  hphl_os_cond_init(&c->notEmpty);
  return c;
}

void hphl_channel_send(void* p, long long v) {
  HphlChannel* c = (HphlChannel*)p;
  if (!c) {
    fprintf(stderr, "hphl: Send em channel nulo\n");
    exit(1);
  }
  /* M_RV1 F9: detectar se vai precisar crescer ANTES de adquirir o mutex. */
  long long newCap = 0;
  long long* nb = NULL;
  long long snap_cnt = __atomic_load_n(&c->count, __ATOMIC_RELAXED);
  long long snap_cap = __atomic_load_n(&c->capacity, __ATOMIC_RELAXED);
  if (snap_cnt >= snap_cap) {
    newCap = snap_cap ? snap_cap * 2 : 4;
    nb = (long long*)calloc((size_t)newCap, sizeof(long long));
    if (!nb) {
      newCap = 0;
    }
  }
  hphl_os_mutex_lock(&c->cs);
  if (newCap > 0 && nb) {
    if (c->capacity >= newCap) {
      free(nb);
    } else {
      for (long long i = 0; i < c->count; i++)
        nb[i] = c->buf[(c->head + i) % c->capacity];
      free(c->buf);
      c->buf = nb;
      __atomic_store_n(&c->capacity, newCap, __ATOMIC_RELAXED);
      c->head = 0;
      c->tail = c->count;
    }
  }
  if (c->count == c->capacity) {
    /* v2 BUG-V2-035: outro sender pode ter enchido o buffer entre o pre-check
     * otimista e o lock; cresce aqui em vez de bloquear indevidamente em notFull. */
    long long growCap = c->capacity ? c->capacity * 2 : 4;
    long long* gb = (long long*)calloc((size_t)growCap, sizeof(long long));
    if (gb) {
      for (long long i = 0; i < c->count; i++)
        gb[i] = c->buf[(c->head + i) % c->capacity];
      free(c->buf);
      c->buf = gb;
      __atomic_store_n(&c->capacity, growCap, __ATOMIC_RELAXED);
      c->head = 0;
      c->tail = c->count;
    } else {
      hphl_gc_enter_native();
      while (c->count == c->capacity)
        hphl_os_cond_wait(&c->notFull, &c->cs);
      c->buf[c->tail] = v;
      c->tail = (c->tail + 1) % c->capacity;
      __atomic_store_n(&c->count, c->count + 1, __ATOMIC_RELAXED);
      hphl_os_cond_signal(&c->notEmpty);
      hphl_os_mutex_unlock(&c->cs);
      hphl_gc_leave_native();
      return;
    }
  }
  c->buf[c->tail] = v;
  c->tail = (c->tail + 1) % c->capacity;
  __atomic_store_n(&c->count, c->count + 1, __ATOMIC_RELAXED);
  hphl_os_cond_signal(&c->notEmpty);
  hphl_os_mutex_unlock(&c->cs);
}

long long hphl_channel_receive(void* p) {
  HphlChannel* c = (HphlChannel*)p;
  if (!c) {
    fprintf(stderr, "hphl: Receive em channel nulo\n");
    exit(1);
  }
  long long v;
  hphl_gc_enter_native();
  hphl_os_mutex_lock(&c->cs);
  while (c->count == 0)
    hphl_os_cond_wait(&c->notEmpty, &c->cs);
  v = c->buf[c->head];
  c->head = (c->head + 1) % c->capacity;
  __atomic_store_n(&c->count, c->count - 1, __ATOMIC_RELAXED);
  hphl_os_cond_signal(&c->notFull);
  hphl_os_mutex_unlock(&c->cs);
  hphl_gc_leave_native();
  return v;
}

/* ---------------------------------------------------------------------------
 * Primitivas de sincronização (v0.24.0, spec §10; v2 RT-V2-003 POSIX parity):
 * mutex   = CRITICAL_SECTION (Windows) / recursive pthread_mutex_t (POSIX)
 * sem     = HANDLE de semáforo (Windows) / mutex+cond+count (POSIX)
 * event   = HANDLE manual-reset (Windows) / mutex+cond+flag (POSIX)
 * barrier = contador + condvar em gerações (portátil Windows + POSIX)
 * ------------------------------------------------------------------------ */
void* hphl_mutex_new(void) {
#ifdef _WIN32
  CRITICAL_SECTION* cs = (CRITICAL_SECTION*)malloc(sizeof(CRITICAL_SECTION));
  if (!cs) {
    fprintf(stderr, "hphl: out of memory em mutex_new\n");
    exit(1);
  }
  InitializeCriticalSection(cs);
  return cs;
#else
  pthread_mutex_t* m = (pthread_mutex_t*)malloc(sizeof(pthread_mutex_t));
  if (!m) {
    fprintf(stderr, "hphl: out of memory em mutex_new\n");
    exit(1);
  }
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
  if (pthread_mutex_init(m, &attr) != 0) {
    pthread_mutexattr_destroy(&attr);
    fprintf(stderr, "hphl: pthread_mutex_init falhou\n");
    exit(1);
  }
  pthread_mutexattr_destroy(&attr);
  return m;
#endif
}

void hphl_mutex_lock(void* p) {
  hphl_gc_enter_native();
  hphl_os_mutex_lock((HphlOsMutex*)p);
  hphl_gc_leave_native();
}

void hphl_mutex_unlock(void* p) {
  hphl_os_mutex_unlock((HphlOsMutex*)p);
}

void hphl_mutex_destroy(void* p) {
  if (!p) return;
  hphl_os_mutex_destroy((HphlOsMutex*)p);
  free(p);
}

/* M_RV1 F11 + v2 RT-V2-003: condition variable cross-platform.
 * hphl_condvar_wait usa o mutex passado pelo chamador em ambas as plataformas. */
typedef struct {
  HphlOsCond cv;
} HphlCondvar;

void* hphl_condvar_new(void) {
  HphlCondvar* c = (HphlCondvar*)calloc(1, sizeof(HphlCondvar));
  if (!c) {
    fprintf(stderr, "hphl: out of memory em condvar_new\n");
    exit(1);
  }
  hphl_os_cond_init(&c->cv);
  return c;
}

void hphl_condvar_wait(void* cv, void* mutex) {
  if (!cv || !mutex) return;
  HphlCondvar* c = (HphlCondvar*)cv;
  hphl_gc_enter_native();
  hphl_os_cond_wait(&c->cv, (HphlOsMutex*)mutex);
  hphl_gc_leave_native();
}

void hphl_condvar_signal(void* cv) {
  if (!cv) return;
  HphlCondvar* c = (HphlCondvar*)cv;
  hphl_os_cond_signal(&c->cv);
}

void hphl_condvar_broadcast(void* cv) {
  if (!cv) return;
  HphlCondvar* c = (HphlCondvar*)cv;
  hphl_os_cond_broadcast(&c->cv);
}

void hphl_condvar_destroy(void* cv) {
  if (!cv) return;
  HphlCondvar* c = (HphlCondvar*)cv;
  hphl_os_cond_destroy(&c->cv);
  free(c);
}

/* M_RV1 F11: atomic intrinsics via GCC __atomic_* (portable). Aceitam
 * endereco de 8 bytes e valor. Retornam o valor lido (load/cas) ou void. */
long long hphl_atomic_load_i64(volatile long long* p) {
  return __atomic_load_n(p, __ATOMIC_SEQ_CST);
}

void hphl_atomic_store_i64(volatile long long* p, long long v) {
  __atomic_store_n(p, v, __ATOMIC_SEQ_CST);
}

long long hphl_atomic_add_i64(volatile long long* p, long long delta) {
  return __atomic_add_fetch(p, delta, __ATOMIC_SEQ_CST);
}

long long hphl_atomic_sub_i64(volatile long long* p, long long delta) {
  return __atomic_sub_fetch(p, delta, __ATOMIC_SEQ_CST);
}

long long hphl_atomic_cas_i64(volatile long long* p, long long expected, long long desired) {
  __atomic_compare_exchange_n(p, &expected, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  return expected;  /* se falhou, retorna o valor real visto */
}

long long hphl_atomic_cas_bool(volatile long long* p, long long expected, long long desired) {
  return __atomic_compare_exchange_n(p, &expected, desired, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) ? 1 : 0;
}

/* M_RV1 F10: forward decls do track/untrack (definidos mais abaixo, apos
 * hphl_barrier). Usados pelos _new/_destroy que vem antes. */
void hphl_track_semaphore(void* p);
void hphl_untrack_semaphore(void* p);
void hphl_track_event(void* p);
void hphl_untrack_event(void* p);
void hphl_track_barrier(void* p);
void hphl_untrack_barrier(void* p);

#ifndef _WIN32
typedef struct {
  HphlOsMutex cs;
  HphlOsCond cv;
  long long count;
} HphlPosixSem;

typedef struct {
  HphlOsMutex cs;
  HphlOsCond cv;
  int signaled;
} HphlPosixEvent;
#endif

void* hphl_semaphore_new(long long n) {
#ifdef _WIN32
  HANDLE h = CreateSemaphoreA(NULL, (LONG)n, 0x7fffffff, NULL);
  if (!h) {
    fprintf(stderr, "hphl: falha ao criar semaphore\n");
    exit(1);
  }
  hphl_track_semaphore((void*)h);
  return (void*)h;
#else
  HphlPosixSem* s = (HphlPosixSem*)calloc(1, sizeof(HphlPosixSem));
  if (!s) {
    fprintf(stderr, "hphl: out of memory em semaphore_new\n");
    exit(1);
  }
  s->count = n < 0 ? 0 : n;
  hphl_os_mutex_init(&s->cs, 0);
  hphl_os_cond_init(&s->cv);
  hphl_track_semaphore((void*)s);
  return (void*)s;
#endif
}

void hphl_semaphore_wait(void* p) {
  hphl_gc_enter_native();
#ifdef _WIN32
  WaitForSingleObject((HANDLE)p, INFINITE);
#else
  HphlPosixSem* s = (HphlPosixSem*)p;
  hphl_os_mutex_lock(&s->cs);
  while (s->count <= 0)
    hphl_os_cond_wait(&s->cv, &s->cs);
  s->count--;
  hphl_os_mutex_unlock(&s->cs);
#endif
  hphl_gc_leave_native();
}

void hphl_semaphore_signal(void* p) {
#ifdef _WIN32
  ReleaseSemaphore((HANDLE)p, 1, NULL);
#else
  HphlPosixSem* s = (HphlPosixSem*)p;
  hphl_os_mutex_lock(&s->cs);
  s->count++;
  hphl_os_cond_signal(&s->cv);
  hphl_os_mutex_unlock(&s->cs);
#endif
}

void hphl_semaphore_destroy(void* p) {
  if (!p) return;
  hphl_untrack_semaphore(p);
#ifdef _WIN32
  CloseHandle((HANDLE)p);
#else
  HphlPosixSem* s = (HphlPosixSem*)p;
  hphl_os_cond_destroy(&s->cv);
  hphl_os_mutex_destroy(&s->cs);
  free(s);
#endif
}

void* hphl_event_new(void) {
#ifdef _WIN32
  HANDLE h = CreateEventA(NULL, TRUE, FALSE, NULL); /* manual-reset, apagado */
  if (!h) {
    fprintf(stderr, "hphl: falha ao criar event\n");
    exit(1);
  }
  hphl_track_event((void*)h);
  return (void*)h;
#else
  HphlPosixEvent* e = (HphlPosixEvent*)calloc(1, sizeof(HphlPosixEvent));
  if (!e) {
    fprintf(stderr, "hphl: out of memory em event_new\n");
    exit(1);
  }
  e->signaled = 0;
  hphl_os_mutex_init(&e->cs, 0);
  hphl_os_cond_init(&e->cv);
  hphl_track_event((void*)e);
  return (void*)e;
#endif
}

void hphl_event_wait(void* p) {
  hphl_gc_enter_native();
#ifdef _WIN32
  WaitForSingleObject((HANDLE)p, INFINITE);
#else
  HphlPosixEvent* e = (HphlPosixEvent*)p;
  hphl_os_mutex_lock(&e->cs);
  while (!e->signaled)
    hphl_os_cond_wait(&e->cv, &e->cs);
  hphl_os_mutex_unlock(&e->cs);
#endif
  hphl_gc_leave_native();
}

void hphl_event_set(void* p) {
#ifdef _WIN32
  SetEvent((HANDLE)p);
#else
  HphlPosixEvent* e = (HphlPosixEvent*)p;
  hphl_os_mutex_lock(&e->cs);
  e->signaled = 1;
  hphl_os_cond_broadcast(&e->cv);
  hphl_os_mutex_unlock(&e->cs);
#endif
}

void hphl_event_reset(void* p) {
#ifdef _WIN32
  ResetEvent((HANDLE)p);
#else
  HphlPosixEvent* e = (HphlPosixEvent*)p;
  hphl_os_mutex_lock(&e->cs);
  e->signaled = 0;
  hphl_os_mutex_unlock(&e->cs);
#endif
}

void hphl_event_destroy(void* p) {
  if (!p) return;
  hphl_untrack_event(p);
#ifdef _WIN32
  CloseHandle((HANDLE)p);
#else
  HphlPosixEvent* e = (HphlPosixEvent*)p;
  hphl_os_cond_destroy(&e->cv);
  hphl_os_mutex_destroy(&e->cs);
  free(e);
#endif
}

typedef struct {
  HphlOsMutex cs;
  HphlOsCond cv;
  long long need;
  long long count;
  long long generation;
} HphlBarrier;

void* hphl_barrier_new(long long n) {
  HphlBarrier* b = (HphlBarrier*)calloc(1, sizeof(HphlBarrier));
  if (!b) {
    fprintf(stderr, "hphl: out of memory em barrier_new\n");
    exit(1);
  }
  b->need = n;
  hphl_os_mutex_init(&b->cs, 0);
  hphl_os_cond_init(&b->cv);
  hphl_track_barrier((void*)b);
  return b;
}

void hphl_barrier_wait(void* p) {
  HphlBarrier* b = (HphlBarrier*)p;
  hphl_gc_enter_native();
  hphl_os_mutex_lock(&b->cs);
  long long gen = b->generation;
  b->count++;
  if (b->count == b->need) {
    b->generation++;
    b->count = 0;
    hphl_os_cond_broadcast(&b->cv);
  } else {
    while (b->generation == gen)
      hphl_os_cond_wait(&b->cv, &b->cs);
  }
  hphl_os_mutex_unlock(&b->cs);
  hphl_gc_leave_native();
}

void hphl_barrier_destroy(void* p) {
  if (!p) return;
  hphl_untrack_barrier(p);
  HphlBarrier* b = (HphlBarrier*)p;
  hphl_os_cond_destroy(&b->cv);
  hphl_os_mutex_destroy(&b->cs);
  free(b);
}

/* M_RV1 F10: tracking de handles abertos para cleanup no exit. */
#define HPHL_HANDLE_TRACK_CAP 256
typedef struct {
  void* ptr;
  int kind;  /* 0=semaphore, 1=event, 2=barrier */
} HphlHandleEntry;
static HphlHandleEntry hphl_handle_track[HPHL_HANDLE_TRACK_CAP];
static int hphl_handle_count = 0;
static HphlOsMutex hphl_handle_cs;
static int hphl_handle_init = 0;

static void hphl_track_init(void) {
  if (hphl_handle_init) return;
  hphl_os_mutex_init(&hphl_handle_cs, 0);
  hphl_handle_init = 1;
}

static void hphl_track_add(void* p, int kind) {
  if (!p) return;
  hphl_track_init();
  hphl_os_mutex_lock(&hphl_handle_cs);
  if (hphl_handle_count >= HPHL_HANDLE_TRACK_CAP) {
    fprintf(stderr, "hphl: handle track overflow (%d); cleanup parcial\n",
            hphl_handle_count);
    hphl_os_mutex_unlock(&hphl_handle_cs);
    return;
  }
  hphl_handle_track[hphl_handle_count].ptr = p;
  hphl_handle_track[hphl_handle_count].kind = kind;
  hphl_handle_count++;
  hphl_os_mutex_unlock(&hphl_handle_cs);
}

static void hphl_track_remove(void* p) {
  if (!p) return;
  if (!hphl_handle_init) return;
  hphl_os_mutex_lock(&hphl_handle_cs);
  for (int i = 0; i < hphl_handle_count; i++) {
    if (hphl_handle_track[i].ptr == p) {
      hphl_handle_track[i] = hphl_handle_track[--hphl_handle_count];
      break;
    }
  }
  hphl_os_mutex_unlock(&hphl_handle_cs);
}

static void hphl_handle_atexit(void) {
  if (!hphl_handle_init) return;
  /* Libera todos os handles ainda abertos (programa terminou sem destroy
   * explicito). Ordem inversa: ultimo criado, primeiro liberado. */
  while (hphl_handle_count > 0) {
    HphlHandleEntry e = hphl_handle_track[--hphl_handle_count];
    switch (e.kind) {
      case 0: /* semaphore */
#ifdef _WIN32
        CloseHandle((HANDLE)e.ptr);
#else
        {
          HphlPosixSem* s = (HphlPosixSem*)e.ptr;
          hphl_os_cond_destroy(&s->cv);
          hphl_os_mutex_destroy(&s->cs);
          free(s);
        }
#endif
        break;
      case 1: /* event */
#ifdef _WIN32
        CloseHandle((HANDLE)e.ptr);
#else
        {
          HphlPosixEvent* ev = (HphlPosixEvent*)e.ptr;
          hphl_os_cond_destroy(&ev->cv);
          hphl_os_mutex_destroy(&ev->cs);
          free(ev);
        }
#endif
        break;
      case 2: /* barrier */
        {
          HphlBarrier* b = (HphlBarrier*)e.ptr;
          hphl_os_cond_destroy(&b->cv);
          hphl_os_mutex_destroy(&b->cs);
          free(b);
          break;
        }
    }
  }
  hphl_os_mutex_destroy(&hphl_handle_cs);
  hphl_handle_init = 0;
}

void hphl_track_semaphore(void* p) { hphl_track_add(p, 0); }
void hphl_track_event(void* p)     { hphl_track_add(p, 1); }
void hphl_track_barrier(void* p)   { hphl_track_add(p, 2); }
void hphl_untrack_semaphore(void* p) { hphl_track_remove(p); }
void hphl_untrack_event(void* p)     { hphl_track_remove(p); }
void hphl_untrack_barrier(void* p)   { hphl_track_remove(p); }

/* O atexit handler e' registrado uma unica vez via __attribute__((constructor))
 * para que programas HP-HL nao precisem chamar init explicitamente. */
__attribute__((constructor))
static void hphl_primitives_init(void) {
  hphl_track_init();
  atexit(hphl_handle_atexit);
}

/* RT-003: Controle de afinidade e prioridade de threads */
int64_t hphl_thread_id(void) {
#ifdef _WIN32
  return (int64_t)GetCurrentThreadId();
#else
  return (int64_t)pthread_self();
#endif
}

int64_t hphl_thread_set_affinity(int64_t mask) {
#ifdef _WIN32
  DWORD_PTR prev = SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)mask);
  return prev != 0 ? 1 : 0;
#elif defined(__linux__)
  cpu_set_t cpuset;
  CPU_ZERO(&cpuset);
  for (int i = 0; i < 64; i++) {
    if (mask & (1ULL << i)) CPU_SET(i, &cpuset);
  }
  return pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset) == 0 ? 1 : 0;
#else
  (void)mask;
  return 0;
#endif
}

int64_t hphl_thread_get_affinity(void) {
#ifdef _WIN32
  DWORD_PTR processAffinity = 0, systemAffinity = 0;
  GetProcessAffinityMask(GetCurrentProcess(), &processAffinity, &systemAffinity);
  return (int64_t)processAffinity;
#else
  return 0;
#endif
}

int64_t hphl_thread_set_priority(int64_t prio) {
#ifdef _WIN32
  int wp = THREAD_PRIORITY_NORMAL;
  if (prio <= -15) wp = THREAD_PRIORITY_IDLE;
  else if (prio <= -2) wp = THREAD_PRIORITY_LOWEST;
  else if (prio == -1) wp = THREAD_PRIORITY_BELOW_NORMAL;
  else if (prio == 0) wp = THREAD_PRIORITY_NORMAL;
  else if (prio == 1) wp = THREAD_PRIORITY_ABOVE_NORMAL;
  else if (prio == 2) wp = THREAD_PRIORITY_HIGHEST;
  else if (prio >= 15) wp = THREAD_PRIORITY_TIME_CRITICAL;
  else wp = (int)prio;
  return SetThreadPriority(GetCurrentThread(), wp) ? 1 : 0;
#else
  (void)prio;
  return 0;
#endif
}

int64_t hphl_thread_get_priority(void) {
#ifdef _WIN32
  return (int64_t)GetThreadPriority(GetCurrentThread());
#else
  return 0;
#endif
}

int64_t hphl_sleep_us(int64_t us) {
  if (us <= 0) {
    hphl_gc_safepoint_poll();
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
    return 0;
  }
  hphl_gc_enter_native();
#ifdef _WIN32
  if (us >= 1000) {
    Sleep((DWORD)(us / 1000));
    us %= 1000;
  }
  if (us > 0) {
    int64_t start = hphl_now_ns();
    int64_t target_ns = us * 1000;
    while ((hphl_now_ns() - start) < target_ns) {
      YieldProcessor();
    }
  }
#else
  struct timespec req;
  req.tv_sec = us / 1000000;
  req.tv_nsec = (us % 1000000) * 1000;
  nanosleep(&req, NULL);
#endif
  hphl_gc_leave_native();
  return 0;
}

