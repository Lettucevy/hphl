#pragma once
#include "runtime.h"

#if defined(__GNUC__) || defined(__clang__)
#define HPHL_THREAD_LOCAL __thread
#elif defined(_MSC_VER)
#define HPHL_THREAD_LOCAL __declspec(thread)
#else
#define HPHL_THREAD_LOCAL _Thread_local
#endif
void hphl_panic(const char* msg);
void hphl_dbg_exc_report(int cod, const char* msg);
void hphl_install_crash_handler(void);

#ifndef HPHL_ARENA_BLOCK_DEFINED
#define HPHL_ARENA_BLOCK_DEFINED
typedef struct HphlArenaBlock {
    struct HphlArenaBlock* next;
    size_t used;
    size_t cap;
    size_t pad;
} HphlArenaBlock;
#endif
void  hphl_arena_free_all(void* arena);
void* hphl_tls_block(void);
void  hphl_concurrency_scan_roots(int (*visit)(void*, void*), void* ud);

/* BIN-001: hooks opcionais em rt_core.o para que executáveis que não usam
 * GC / concorrência / debug / scratch não puxem esses módulos no link. */
extern void (*hphl_dbg_exc_report_hook)(int cod, const char* msg);
extern void (*hphl_dbg_reg_thread_hook)(unsigned long tid, const char* name);
extern void (*hphl_gc_ext_root_scanner_hook)(int (*visit)(void*, void*), void* ud);
extern void (*hphl_telemetry_gc_hook)(long long* colls, long long* freed);
extern int  (*hphl_telemetry_scratch_hook)(void);
extern void* (*hphl_scratch_alloc_hook)(size_t n);
extern void (*hphl_telemetry_task_hook)(int* workers, unsigned long long* tid, const void** tfn, int* pending);
extern void (*hphl_gc_native_enter_hook)(void);
extern void (*hphl_gc_native_leave_hook)(void);
extern void (*hphl_gc_safepoint_hook)(void);
extern volatile int hphl_gc_stw_flag;
extern void (*hphl_software_crash_hook)(const char* cls, const char* custom_msg, const void* caller_pc);
extern const char* g_err_file_ptr;
extern int* g_err_line_ptr;
extern char** hphl_argv;
extern int hphl_argc;

static inline void hphl_report_dbg_exc(int cod, const char* msg) {
    if (hphl_dbg_exc_report_hook) hphl_dbg_exc_report_hook(cod, msg);
}
/* Fase 1.4: reserva stack para o handler rodar mesmo sob STACK_OVERFLOW
 * (SetThreadStackGuarantee no Windows; no-op nas demais plataformas).
 * Deve ser chamada em toda thread que rode código HP-HL. */
void hphl_reserve_handler_stack(void);

/* ==== Localização de erro em runtime ====
 * O codegen publica a linha corrente e o runtime a anexa às mensagens de
 * erro (bounds check, null check, panic), para que o programador veja
 * "arquivo:linha" em vez de um código de exceção do Windows.
 * hphl_err_where() devolve "" se nada foi publicado. */
void hphl_err_set_location(const char* file, int line);
void hphl_err_clear_location(void);
void hphl_err_register(const char* file, int* lineSlot);
const char* hphl_err_where(void);
void hphl_register_fn_symbols(uint64_t count, const void* entries, const char* lang);
void* hphl_exc_new(void);
void  hphl_exc_free(void* p);
void  hphl_exc_push(void* p);
int   hphl_exc_begin(void* rec);
void  hphl_exc_end(void* p);
void* hphl_exc_payload(void* p);
void  hphl_throw(void* payload);
void* hphl_box_i64(long long v);
long long hphl_unbox_i64(void* p);
/* COMPAT-2 (Sprint 4): versão de ABI do runtime. Programa aborta se
 * não bater com HPHL_RUNTIME_ABI_VERSION do header. */
int hphl_runtime_abi_version(void);
void* hphl_list_new(void);
void* hphl_list_new_elem(long long elemSize, long long scan);
void* hphl_list_with_cap(long long cap);
void* hphl_list_with_cap_elem(long long cap, long long elemSize, long long scan);
void hphl_list_add_i(void*, long long);
long long hphl_list_pop(void*);
long long hphl_list_len(void*);
void* hphl_list_data(void*);
void hphl_gc_register(void*);
void hphl_gc_unregister(void*);
long long hphl_gc_sweep(void);
int hphl_gc_step(int budget);
int hphl_gc_step_us(int budget_us);
void hphl_gc_safepoint_poll(void);
void hphl_gc_safepoint_slow(void);
void hphl_gc_enter_native(void);
void hphl_gc_leave_native(void);
void hphl_gc_enter_idle(void);
void hphl_gc_leave_idle(void);
void hphl_gc_cards_clear(void);
void hphl_gc_disable(void);
void hphl_gc_enable(void);
void hphl_gc_collect(void);
long long hphl_gc_stats_collections(void);
long long hphl_gc_stats_freed(void);
void hphl_gc_stats_snapshot(void* out_ptr);
void hphl_write_barrier(void* old_obj, void* field_addr);
void hphl_write_barrier_slow(void* old_obj, void* field_addr);
/* M29: conservative stack scan + thread cache (BDWGC/rpmalloc-inspired) */
void hphl_gc_push_stack(void* lo_addr, void* hi_addr);
void* hphl_tc_alloc(size_t n);
void  hphl_tc_free(void* p, size_t n);
/* M29: batch GC root registration (evita 64 bytes de stack por root) */
void hphl_gc_add_roots_batch(void** slots, int n);
void hphl_gc_remove_roots_batch(void** slots, int n);
/* M29 FIX: versão baseada em offsets (endereços calculados em runtime) */
/* Offsets are emitted as assembler .quad values. Do not use long here:
 * Windows uses LLP64, where long is only 32 bits. */
void hphl_gc_register_slots(const int64_t* offs, void* base, int n);
void hphl_gc_unregister_slots(const int64_t* offs, void* base, int n);
void hphl_gc_pop_roots(int n);
/* Frame-scoped roots (LLVM): push registra slots + empilha a marca;
 * pop restaura a marca (balanceado por construção em todo return). */
void hphl_gc_frame_push(void** slots, int n);
void hphl_gc_frame_pop(void);
/* M33/v2 Fase 2: batch por enderecos diretos (LLVM allocas) — transiente */
void hphl_gc_register_addrs(void** slots, int n);
void hphl_gc_push_root1(void* s0);
void hphl_gc_push_root2(void* s0, void* s1);
void hphl_gc_push_root3(void* s0, void* s1, void* s2);
void hphl_gc_pop_roots1(void);
void hphl_gc_pop_roots2(void);
void hphl_gc_pop_roots3(void);
/* GC-007 (ABI 200): header GC enxuto de 8 bytes em ((unsigned long long*)p)[-1]
 *  [31:0]  size         (32b, até 4 GiB)
 *  [32]    GEN_BIT      (0 = young, 1 = old)
 *  [33]    MARK_BIT
 *  [34]    SCAN_ALL_BIT
 *  [35]    NOSCAN_BIT
 *  [36]    CARD_BIT
 *  [37]    TLAB_BIT
 *  [38]    SCRATCH_BIT
 *  [39]    SSO_BIT
 *  [40]    DEAD_BIT
 *  [41]    RC_BIT       (side-table refcount só se hphl_shared_retain for usado)
 *  [61:42] classId      (20b: até 1.048.575 classes — fecha BUG-V2-004)
 *  [62]    0            (magic guard bit)
 *  [63]    MAGIC_BIT    (1)
 */
#define HPHL_HDR_SIZE_MASK     0xFFFFFFFFULL
#define HPHL_HDR_GEN_BIT       (1ULL << 32)
#define HPHL_HDR_MARK_BIT      (1ULL << 33)
#define HPHL_HDR_SCAN_ALL_BIT  (1ULL << 34)
#define HPHL_HDR_NOSCAN_BIT    (1ULL << 35)
#define HPHL_HDR_CARD_BIT      (1ULL << 36)
#define HPHL_HDR_TLAB_BIT      (1ULL << 37)
#define HPHL_HDR_SCRATCH_BIT   (1ULL << 38)
#define HPHL_HDR_SSO_BIT       (1ULL << 39)
#define HPHL_HDR_EXACT_STR_BIT HPHL_HDR_SSO_BIT
#define HPHL_HDR_DEAD_BIT      (1ULL << 40)
#define HPHL_HDR_RC_BIT        (1ULL << 41)
#define HPHL_HDR_CLSID_SHIFT   42
#define HPHL_HDR_CLSID_MASK    (0xFFFFFULL << 42)
#define HPHL_HDR_CLSID_MAX     1048575
#define HPHL_HDR_MAGIC_MASK    (3ULL << 62)
#define HPHL_HDR_MAGIC_BIT     (1ULL << 63)
#define HPHL_HDR_PTR(p)        ((unsigned long long*)(p) - 1)
#define HPHL_HDR_WORD(p)       (*HPHL_HDR_PTR(p))
void* hphl_shared_alloc(size_t n);
void* hphl_shared_alloc_pod_copy(const void* src, size_t n);
/* M33/v2 Fase 2b: bloco array de slots de ponteiro (scan total validado) */
void* hphl_gc_alloc_array(size_t nbytes);
/* M31 + v2 RT-V2-005: strings gerenciadas pelo GC com tamanho O(1) */
void* hphl_str_alloc(size_t n);
void* hphl_str_alloc_exact(size_t len);
int64_t hphl_str_exact_len(const char* s);
char* hphl_str_concat_n(int64_t n, const char** parts);
void* hphl_sso_alloc(size_t n);
int hphl_is_sso(const char* s);
int hphl_gc_is_managed(void* p);
void hphl_gc_free_managed(void* p);
void* hphl_callback_bind(void* target, void* userdata);
int64_t hphl_test_invoke_cb2(void* fn, int64_t a1, int64_t a2);
void* hphl_struct_alloc(size_t n);
void* hphl_struct_copy(const void* src, size_t n);
void* hphl_struct_copy_pod(const void* src, size_t n);
void* hphl_pod_return_copy(const void* src, size_t n);
void* hphl_struct_save(void);
void hphl_struct_restore(void* mark);
void* hphl_llvm_arena_save(void);
void* hphl_llvm_arena_alloc(size_t n);
void hphl_llvm_arena_reset(void* save_ptr);
void* hphl_scratch_mark(void);
void  hphl_scratch_reset(void* old_ptr);
void* hphl_scratch_alloc(size_t n);
int   hphl_in_scratch(void);
int   hphl_is_scratch_ptr(void* p);

/* Concurrency & Async Tasks */
int   hphl_current_worker_id(void);
long long hphl_worker_count(void);
int   hphl_active_worker_pool_size(void);
unsigned long long hphl_current_task_id(void);
const void* hphl_current_task_fn(void);
int   hphl_pending_task_count(void);
void* hphl_task_create_async(void);
void  hphl_task_complete_async(void* task, int64_t result);

/* Async Net API (IOCP / io_uring) */
int64_t hphl_net_driver_type(void);
int64_t hphl_net_attach_iocp(int64_t s);
void*   hphl_net_recv_async(int64_t s, void* buf, int64_t len);
void*   hphl_net_send_async(int64_t s, const void* data, int64_t len);
void*   hphl_net_accept_async(int64_t s);
void*   hphl_net_connect_async(int64_t s, const char* host, int64_t port);
void*   hphl_net_udp_recv_async(int64_t s, void* buf, int64_t maxlen, void* fromIp, int64_t cap, void* fromPort);
void*   hphl_net_udp_send_async(int64_t s, const char* ip, int64_t port, const void* data, int64_t len);

/* Atomic intrinsics */
long long hphl_atomic_load_i64(volatile long long* p);
void      hphl_atomic_store_i64(volatile long long* p, long long v);
long long hphl_atomic_add_i64(volatile long long* p, long long delta);
long long hphl_atomic_sub_i64(volatile long long* p, long long delta);
long long hphl_atomic_cas_i64(volatile long long* p, long long expected, long long desired);
long long hphl_atomic_cas_bool(volatile long long* p, long long expected, long long desired);

/* OS & Path builtins */
void hphl_init_args(int argc, char** argv);
void* hphl_exe_icon(void);
char* hphl_os_name(void);
char* hphl_path_sep(void);
char* hphl_path_normalize(const char* p);
char* hphl_path_join(const char* a, const char* b);
char* hphl_path_dir(const char* p);
char* hphl_path_base(const char* p);
char* hphl_path_ext(const char* p);
int64_t hphl_path_is_abs(const char* p);

/* Tensor runtime operations */
void* hphl_tensor_alloc(size_t nbytes);
void hphl_tensor_free(void* ptr);
void hphl_tensor_matmul_f32(const float* a, const float* b, float* c, int64_t m, int64_t k, int64_t n);
void hphl_tensor_matmul_f64(const double* a, const double* b, double* c, int64_t m, int64_t k, int64_t n);
int64_t hphl_cpu_count(void);
void hphl_tensor_add_f64(const double* a, const double* b, double* c, int64_t n);
void hphl_tensor_sub_f64(const double* a, const double* b, double* c, int64_t n);
void hphl_tensor_mul_f64(const double* a, const double* b, double* c, int64_t n);
void hphl_tensor_scale_f64(const double* a, double scalar, double* c, int64_t n);
void hphl_tensor_add_bias_f64(const double* a, const double* bias, double* c, int64_t m, int64_t n);
void hphl_tensor_transpose_f64(const double* a, double* c, int64_t m, int64_t n);
void hphl_tensor_softmax_f64(const double* a, double* c, int64_t m, int64_t n);
void hphl_tensor_rmsnorm_f64(const double* a, const double* weight, double* c, int64_t m, int64_t n, double eps);
void hphl_tensor_layernorm_f64(const double* a, const double* gamma, const double* beta, double* c, int64_t m, int64_t n, double eps);
void hphl_tensor_gelu_f64(const double* a, double* c, int64_t n);
void hphl_tensor_conv2d_f64(const double* in, const double* k, double* out, int64_t in_h, int64_t in_w, int64_t k_h, int64_t k_w);
void hphl_tensor_maxpool2d_f64(const double* in, double* out, int64_t in_h, int64_t in_w, int64_t pool_size);

/* RT-004 & RT-005: Relógio monotônico de alta precisão e acessos volatile MMIO */
int64_t hphl_now_ns(void);
int64_t hphl_clock_monotonic_ns(void);
void    hphl_mem_poke_volatile_u8(void* p, int64_t off, int64_t v);
int64_t hphl_mem_peek_volatile_u8(void* p, int64_t off);
void    hphl_mem_poke_volatile_u16(void* p, int64_t off, int64_t v);
int64_t hphl_mem_peek_volatile_u16(void* p, int64_t off);
void    hphl_mem_poke_volatile_u32(void* p, int64_t off, int64_t v);
int64_t hphl_mem_peek_volatile_u32(void* p, int64_t off);
void    hphl_mem_poke_volatile_u64(void* p, int64_t off, int64_t v);
int64_t hphl_mem_peek_volatile_u64(void* p, int64_t off);
void    hphl_mem_barrier(void);

/* RT-003: Thread control & high-precision delay */
int64_t hphl_thread_id(void);
int64_t hphl_thread_set_affinity(int64_t mask);
int64_t hphl_thread_get_affinity(void);
int64_t hphl_thread_set_priority(int64_t prio);
int64_t hphl_thread_get_priority(void);
int64_t hphl_sleep_us(int64_t us);

/* RT-006: Latency profiler & deadline tracking */
int64_t hphl_latency_start(void);
int64_t hphl_latency_record(const char* name, int64_t start_ns);
void    hphl_latency_set_deadline(const char* name, int64_t deadline_ns);
int64_t hphl_latency_count(const char* name);
int64_t hphl_latency_min_ns(const char* name);
int64_t hphl_latency_max_ns(const char* name);
int64_t hphl_latency_avg_ns(const char* name);
int64_t hphl_latency_deadlines_exceeded(const char* name);
int64_t hphl_latency_p50_ns(const char* name);
int64_t hphl_latency_p90_ns(const char* name);
int64_t hphl_latency_p99_ns(const char* name);
void    hphl_latency_reset(const char* name);

/* ABI-001 test helpers */
typedef struct { int32_t x; int32_t y; } HphlTestPoint8;
typedef struct { int32_t a; int32_t b; int32_t c; int32_t d; } HphlTestRect16;
int32_t hphl_test_point_sum(HphlTestPoint8 p);
HphlTestPoint8 hphl_test_point_add(HphlTestPoint8 p1, HphlTestPoint8 p2);
int32_t hphl_test_rect_area(HphlTestRect16 r);
