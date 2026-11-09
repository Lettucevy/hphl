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
void* hphl_list_new_elem(long long elemSize);
void* hphl_list_with_cap(long long cap);
void* hphl_list_with_cap_elem(long long cap, long long elemSize);
void hphl_list_add_i(void*, long long);
long long hphl_list_pop(void*);
long long hphl_list_len(void*);
void* hphl_list_data(void*);
void hphl_gc_register(void*);
void hphl_gc_unregister(void*);
long long hphl_gc_sweep(void);
int hphl_gc_step(int budget);
void hphl_gc_cards_clear(void);
long long hphl_gc_stats_collections(void);
long long hphl_gc_stats_freed(void);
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
#ifndef HPHL_HDR_NOSCAN_BIT
#define HPHL_HDR_NOSCAN_BIT (1ULL << 48)
#endif
void* hphl_shared_alloc(size_t n);
void* hphl_shared_alloc_pod_copy(const void* src, size_t n);
/* M33/v2 Fase 2b: bloco array de slots de ponteiro (scan total validado) */
void* hphl_gc_alloc_array(size_t nbytes);
/* M31: strings gerenciadas pelo GC (header + registro; sweep coleta) */
void* hphl_str_alloc(size_t n);
int hphl_gc_is_managed(void* p);
void hphl_gc_free_managed(void* p);
void* hphl_struct_alloc(size_t n);
void* hphl_struct_copy(const void* src, size_t n);
void* hphl_struct_copy_pod(const void* src, size_t n);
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
