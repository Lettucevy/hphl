// stdbuiltins.cpp — M12.0 (v0.54.0): tabela da biblioteca padrão.
// Adicionar uma função = uma entrada aqui + implementação em runtime.c.
// Grupos: math (v0.54.1), string query/transform (v0.54.2-3), file IO
// (v0.54.4), extras (v0.54.5).
#include "stdbuiltins.h"


namespace hphl {

const std::vector<StdBuiltin>& stdBuiltinTable() {
  static const std::vector<StdBuiltin> table = {
      // ---- piloto M12.0: abs(int)/abs(double) + pow (libm) ----
      {"abs", {SBType::Int}, SBType::Int, "hphl_abs_i64"},
      {"abs", {SBType::Float}, SBType::Float, "hphl_abs_f64"},
      {"pow", {SBType::Float, SBType::Float}, SBType::Float, "hphl_pow"},
      // ---- M12.1 (v0.54.1): math completo ----
      {"min", {SBType::Int, SBType::Int}, SBType::Int, "hphl_min_i64"},
      {"max", {SBType::Int, SBType::Int}, SBType::Int, "hphl_max_i64"},
      {"min", {SBType::Float, SBType::Float}, SBType::Float, "fmin"},
      {"max", {SBType::Float, SBType::Float}, SBType::Float, "fmax"},
      {"floor", {SBType::Float}, SBType::Float, "hphl_floor"},   // wrapper
      {"ceil", {SBType::Float}, SBType::Float, "hphl_ceil"},     // wrapper
      {"round", {SBType::Float}, SBType::Float, "hphl_round"},   // wrapper
      {"fmod", {SBType::Float, SBType::Float}, SBType::Float, "hphl_fmod"}, // wrapper
      {"PI", {}, SBType::Float, "hphl_pi"},
      {"E", {}, SBType::Float, "hphl_e"},
      // M27 math:
      {"sqrt", {SBType::Float}, SBType::Float, "hphl_sqrt"},
      {"sin", {SBType::Float}, SBType::Float, "hphl_sin"},
      {"cos", {SBType::Float}, SBType::Float, "hphl_cos"},
      {"tan", {SBType::Float}, SBType::Float, "hphl_tan"},
      {"tanh", {SBType::Float}, SBType::Float, "hphl_tanh"},
      {"log", {SBType::Float}, SBType::Float, "hphl_log"},
      {"exp", {SBType::Float}, SBType::Float, "hphl_exp"},
      {"trunc", {SBType::Float}, SBType::Float, "hphl_trunc"},
      {"asin", {SBType::Float}, SBType::Float, "hphl_asin"},
      {"acos", {SBType::Float}, SBType::Float, "hphl_acos"},
      {"atan", {SBType::Float}, SBType::Float, "hphl_atan"},
      {"atan2", {SBType::Float, SBType::Float}, SBType::Float, "hphl_atan2"},
      {"log2", {SBType::Float}, SBType::Float, "hphl_log2"},
      {"exp2", {SBType::Float}, SBType::Float, "hphl_exp2"},
      // ---- M12.2 (v0.54.2): string query ----
      {"str_len", {SBType::Str}, SBType::Int, "hphl_str_len"},
      {"str_assign", {SBType::Ptr, SBType::Ptr}, SBType::Void, "hphl_str_assign"},
      {"sub_str", {SBType::Str, SBType::Int, SBType::Int}, SBType::Str,
       "hphl_str_sub"},
      {"index_of", {SBType::Str, SBType::Str}, SBType::Int,
       "hphl_str_index_of"},
      // M27 string:
      {"char_at", {SBType::Str, SBType::Int}, SBType::Str,
       "hphl_str_char_at"},
      {"charAt", {SBType::Str, SBType::Int}, SBType::Str,
       "hphl_str_char_at"},
      {"ord", {SBType::Str}, SBType::Int, "hphl_str_ord"},
      {"ord", {SBType::Str, SBType::Int}, SBType::Int, "hphl_str_ord_at"},
      {"chr", {SBType::Int}, SBType::Str, "hphl_str_chr"},
      {"last_index_of", {SBType::Str, SBType::Str}, SBType::Int,
       "hphl_str_last_index_of"},
      {"lastIndexOf", {SBType::Str, SBType::Str}, SBType::Int,
       "hphl_str_last_index_of"},
      {"contains", {SBType::Str, SBType::Str}, SBType::Bool,
       "hphl_str_contains"},
      {"starts_with", {SBType::Str, SBType::Str}, SBType::Bool,
       "hphl_str_starts"},
      {"ends_with", {SBType::Str, SBType::Str}, SBType::Bool,
       "hphl_str_ends"},
      {"up_case", {SBType::Str}, SBType::Str, "hphl_str_up"},
      {"down_case", {SBType::Str}, SBType::Str, "hphl_str_down"},
      {"toUpper", {SBType::Str}, SBType::Str, "hphl_str_up"},
      {"toLower", {SBType::Str}, SBType::Str, "hphl_str_down"},
      {"trim", {SBType::Str}, SBType::Str, "hphl_str_trim"},
      {"padLeft", {SBType::Str, SBType::Int, SBType::Str}, SBType::Str, "hphl_str_pad_left"},
      {"padRight", {SBType::Str, SBType::Int, SBType::Str}, SBType::Str, "hphl_str_pad_right"},
      {"format", {SBType::Str, SBType::Str}, SBType::Str, "hphl_str_format"},
      {"format", {SBType::Str, SBType::Int}, SBType::Str, "hphl_str_format_int"},
      {"format", {SBType::Str, SBType::Float}, SBType::Str, "hphl_str_format_float"},
      // ---- M12.3 (v0.54.3): string transform + parse ----
      {"replace", {SBType::Str, SBType::Str, SBType::Str}, SBType::Str,
       "hphl_str_replace"},
      {"split", {SBType::Str, SBType::Str}, SBType::List, "hphl_split"},
      {"join", {SBType::List, SBType::Str}, SBType::Str, "hphl_join"},
      {"parse_int", {SBType::Str}, SBType::Int, "hphl_parse_int"},
      {"parse_float", {SBType::Str}, SBType::Float, "hphl_parse_f64"},
      {"is_numeric", {SBType::Str}, SBType::Bool, "hphl_is_numeric"},
      {"hphl_gas_str", {SBType::Str}, SBType::Str, "hphl_gas_str"},
      {"gas_str", {SBType::Str}, SBType::Str, "hphl_gas_str"},
      // Console IO
      {"read_line", {}, SBType::Str, "hphl_read_line"},
      {"readline", {}, SBType::Str, "hphl_read_line"},
      // ---- M12.4 (v0.54.4): file IO ----
      {"read_file", {SBType::Str}, SBType::Str, "hphl_read_file"},
      {"write_file", {SBType::Str, SBType::Str}, SBType::Bool,
       "hphl_write_file"},
      {"append_file", {SBType::Str, SBType::Str}, SBType::Bool,
       "hphl_append_file"},
      {"file_exists", {SBType::Str}, SBType::Bool, "hphl_file_exists"},
      {"dir_exists", {SBType::Str}, SBType::Bool, "hphl_dir_exists"},
      {"remove_file", {SBType::Str}, SBType::Bool, "hphl_remove_file"},
      // FNV-1a 64 dos bytes crus: `string` para no primeiro NUL, entao
      // hashear conteudo binario (png/spv/mesh) so funciona no runtime.
      {"file_hash", {SBType::Str}, SBType::Int64, "hphl_file_hash"},
      // Leitura binaria crua para buffer do chamador (mem_alloc): devolve
      // bytes lidos, -1 em erro. `read_file` nao serve (trunca no NUL).
      {"read_bytes", {SBType::Str, SBType::Ptr, SBType::Int}, SBType::Int,
       "hphl_read_bytes"},
      {"write_bytes", {SBType::Str, SBType::Ptr, SBType::Int}, SBType::Int,
       "hphl_write_bytes"},
      // M27 file:
      {"mkdir", {SBType::Str}, SBType::Bool, "hphl_mkdir"},
      {"list_dir", {SBType::Str}, SBType::List, "hphl_list_dir"},
      {"read_lines", {SBType::Str}, SBType::List, "hphl_read_lines"},
      {"write_lines", {SBType::Str, SBType::List}, SBType::Bool, "hphl_write_lines"},
      {"stat", {SBType::Str}, SBType::Str, "hphl_stat"},
      // M_RV1 G5: JSON (parse/stringify already via json.cpp, get/set new)
      {"json_parse", {SBType::Str}, SBType::Str, "hphl_json_parse"},
      {"json_stringify", {SBType::Str}, SBType::Str, "hphl_json_stringify"},
      {"json_get", {SBType::Str, SBType::Str}, SBType::Str, "hphl_json_get"},
      {"json_set", {SBType::Str, SBType::Str, SBType::Str}, SBType::Str, "hphl_json_set"},
      // ---- M12.5 (v0.54.5): extras ----
      {"random", {}, SBType::Float, "hphl_random"},
      {"random_int", {SBType::Int, SBType::Int}, SBType::Int,
       "hphl_random_int"},
      {"sleep_ms", {SBType::Int}, SBType::Int, "hphl_sleep_ms"},
      {"sleep_us", {SBType::Int}, SBType::Int, "hphl_sleep_us"},
      {"env_var", {SBType::Str}, SBType::Str, "hphl_env_var"},
      {"exit_prog", {SBType::Int}, SBType::Int, "hphl_exit_prog"},
      // M27 system & OS / Path:
      {"args", {}, SBType::List, "hphl_args"},
      {"set_env", {SBType::Str, SBType::Str}, SBType::Int, "hphl_set_env"},
      {"abort", {}, SBType::Void, "hphl_abort"},
      {"assert", {SBType::Int, SBType::Str}, SBType::Void, "hphl_assert"},
      {"os_name", {}, SBType::Str, "hphl_os_name"},
      {"path_sep", {}, SBType::Str, "hphl_path_sep"},
      {"path_normalize", {SBType::Str}, SBType::Str, "hphl_path_normalize"},
      {"path_join", {SBType::Str, SBType::Str}, SBType::Str, "hphl_path_join"},
      {"path_dir", {SBType::Str}, SBType::Str, "hphl_path_dir"},
      {"path_base", {SBType::Str}, SBType::Str, "hphl_path_base"},
      {"path_ext", {SBType::Str}, SBType::Str, "hphl_path_ext"},
      {"path_is_abs", {SBType::Str}, SBType::Bool, "hphl_path_is_abs"},
      {"exe_icon", {}, SBType::Ptr, "hphl_exe_icon"},
      // M27 datetime & RT-004:
      {"now", {}, SBType::Int, "hphl_now"},
      {"now_ms", {}, SBType::Int, "hphl_now_ms"},
      {"now_us", {}, SBType::Int, "hphl_now_us"},
      {"now_ns", {}, SBType::Int, "hphl_now_ns"},
      {"clock_monotonic_ns", {}, SBType::Int, "hphl_clock_monotonic_ns"},
      {"formatDate", {SBType::Int, SBType::Str}, SBType::Str, "hphl_format_date"},
      {"parseDate", {SBType::Str, SBType::Str}, SBType::Int, "hphl_parse_date"},
      // REDE FOI REMOVIDA DA LINGUAGEM.
      // socket/bind/connect/listen/accept/send/recv/close_socket e
      // udp_sendto/udp_recvfrom/udp_set_nonblock/udp_send_bytes/
      // udp_recv_bytes saíram de stdbuiltins e foram para o pacote
      // `net` (packages/net). Rede nunca foi parte da linguagem em
      // nenhuma linguagem de propósito — Go/Rust/Python/JS têm stdlib
      // ou pacote, nunca sintaxe. Os símbolos hphl_* continuam no
      // runtime e o pacote os acessa por `extern` sem nome de lib
      // (linkage direto), como `extern int system(...)`.
      // Benefício: mexer no protocolo/codec/transportar TCP passa a ser
      // editar .hphl do pacote, sem rebuildar o compilador.
      //
      // ---- M20 1.4 ----
      {"gc_pressure", {}, SBType::Int, "hphl_gc_pressure"},
      {"gc_collect", {}, SBType::Void, "hphl_gc_collect"},
      {"gc_minor", {}, SBType::Int, "hphl_gc_minor"},
      {"gc_disable", {}, SBType::Void, "hphl_gc_disable"},
      {"gc_enable", {}, SBType::Void, "hphl_gc_enable"},
      {"gc_step_us", {SBType::Int}, SBType::Bool, "hphl_gc_step_us"},
      // ABI-006: Callbacks com userdata / trampolines
      {"callback_bind", {SBType::Ptr, SBType::Ptr}, SBType::Ptr, "hphl_callback_bind"},
      {"test_invoke_cb2", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Int, "hphl_test_invoke_cb2"},
      // SSO inspection
      {"str_is_sso", {SBType::Str}, SBType::Bool, "hphl_is_sso"},
      // ---- M31: estatísticas do GC (leitura; sem alocação) ----
      {"gc_collections", {}, SBType::Int, "hphl_gc_stats_collections"},
      {"gc_freed", {}, SBType::Int, "hphl_gc_stats_freed"},
      {"gc_max_pause_ns", {}, SBType::Int, "hphl_gc_stats_max_pause"},
      {"gc_last_freed", {}, SBType::Int, "hphl_gc_stats_last_freed"},
      {"gc_stats_snapshot", {SBType::Ptr}, SBType::Void, "hphl_gc_stats_snapshot"},
      // ---- M_RV1 F11: mutex, condvar, atomic ----
      // mutex/condvar/atomic_int_ptr: handle opaco de 8 bytes (tipo Ptr).
      // O codegen deve passar o ENDEREÇO do slot (Ptr), não o valor.
      // atomic intrinsics operam no endereco passado (volatile long long*).
      {"mutex_new", {}, SBType::Ptr, "hphl_mutex_new"},
      {"mutex_lock", {SBType::Ptr}, SBType::Void, "hphl_mutex_lock"},
      {"mutex_unlock", {SBType::Ptr}, SBType::Void, "hphl_mutex_unlock"},
      {"mutex_destroy", {SBType::Ptr}, SBType::Void, "hphl_mutex_destroy"},
      {"condvar_new", {}, SBType::Ptr, "hphl_condvar_new"},
      {"condvar_wait", {SBType::Ptr, SBType::Ptr}, SBType::Void, "hphl_condvar_wait"},
      {"condvar_signal", {SBType::Ptr}, SBType::Void, "hphl_condvar_signal"},
      {"condvar_broadcast", {SBType::Ptr}, SBType::Void, "hphl_condvar_broadcast"},
      {"condvar_destroy", {SBType::Ptr}, SBType::Void, "hphl_condvar_destroy"},
      {"atomic_load_i64", {SBType::Ptr}, SBType::Int, "hphl_atomic_load_i64"},
      {"atomic_load", {SBType::Ptr}, SBType::Int, "hphl_atomic_load_i64"},
      {"atomic_store_i64", {SBType::Ptr, SBType::Int}, SBType::Void, "hphl_atomic_store_i64"},
      {"atomic_store", {SBType::Ptr, SBType::Int}, SBType::Void, "hphl_atomic_store_i64"},
      {"atomic_add_i64", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_atomic_add_i64"},
      {"atomic_add", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_atomic_add_i64"},
      {"atomic_sub_i64", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_atomic_sub_i64"},
      {"atomic_sub", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_atomic_sub_i64"},
      {"atomic_cas_i64", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Int, "hphl_atomic_cas_i64"},
      {"atomic_cas_val", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Int, "hphl_atomic_cas_i64"},
      {"atomic_cas_bool", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Bool, "hphl_atomic_cas_bool"},
      {"atomic_cas", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Bool, "hphl_atomic_cas_bool"},
      // ---- RT-003: Thread control & afinidade ----
      {"thread_id", {}, SBType::Int, "hphl_thread_id"},
      {"thread_set_affinity", {SBType::Int}, SBType::Int, "hphl_thread_set_affinity"},
      {"thread_get_affinity", {}, SBType::Int, "hphl_thread_get_affinity"},
      {"thread_set_priority", {SBType::Int}, SBType::Int, "hphl_thread_set_priority"},
      {"thread_get_priority", {}, SBType::Int, "hphl_thread_get_priority"},
      // ---- RT-006: Latency profiler & deadline tracking ----
      {"latency_start", {}, SBType::Int, "hphl_latency_start"},
      {"latency_record", {SBType::Str, SBType::Int}, SBType::Int, "hphl_latency_record"},
      {"latency_set_deadline", {SBType::Str, SBType::Int}, SBType::Void, "hphl_latency_set_deadline"},
      {"latency_count", {SBType::Str}, SBType::Int, "hphl_latency_count"},
      {"latency_min_ns", {SBType::Str}, SBType::Int, "hphl_latency_min_ns"},
      {"latency_max_ns", {SBType::Str}, SBType::Int, "hphl_latency_max_ns"},
      {"latency_avg_ns", {SBType::Str}, SBType::Int, "hphl_latency_avg_ns"},
      {"latency_deadlines_exceeded", {SBType::Str}, SBType::Int, "hphl_latency_deadlines_exceeded"},
      {"latency_p50_ns", {SBType::Str}, SBType::Int, "hphl_latency_p50_ns"},
      {"latency_p90_ns", {SBType::Str}, SBType::Int, "hphl_latency_p90_ns"},
      {"latency_p99_ns", {SBType::Str}, SBType::Int, "hphl_latency_p99_ns"},
      {"latency_reset", {SBType::Str}, SBType::Void, "hphl_latency_reset"},
      // ---- Fase 6.4: Primitivas de Scratchpad ----
      {"scratch_mark", {}, SBType::Ptr, "hphl_scratch_mark"},
      {"scratch_reset", {SBType::Ptr}, SBType::Void, "hphl_scratch_reset"},
      // ---- M_RV1 IMG: manipulação de imagens (list<int> RGB flat + w/h) ----
      {"img_grayscale", {SBType::List}, SBType::ListInt, "hphl_img_grayscale"},
      {"img_flip_h", {SBType::List, SBType::Int, SBType::Int}, SBType::ListInt, "hphl_img_flip_h"},
      {"img_resize", {SBType::List, SBType::Int, SBType::Int, SBType::Int, SBType::Int}, SBType::ListInt, "hphl_img_resize"},
      {"img_blur", {SBType::List, SBType::Int, SBType::Int, SBType::Int}, SBType::ListInt, "hphl_img_blur"},
      {"img_ppm_save", {SBType::Str, SBType::List, SBType::Int, SBType::Int}, SBType::Bool, "hphl_img_ppm_save"},
      {"img_ppm_load", {SBType::Str}, SBType::ListInt, "hphl_img_ppm_load"},
      {"img_load", {SBType::Str}, SBType::ListInt, "hphl_img_ppm_load"},
      {"img_png_save", {SBType::Str, SBType::List, SBType::Int, SBType::Int}, SBType::Bool, "hphl_img_png_save"},
      // ---- Khronos validation layer (shim em C, ver runtime/debug/vkdebug.c) ----
      // O shim existe porque a layer só imprime diagnostics se a instância
      // criar um VkDebugUtilsMessengerEXT, e o HP-HL não tem tipo de
      // ponteiro-de-função para passar o callback. HPHL_VK_VALIDATION=1 liga.
      {"vk_debug_enable", {}, SBType::Bool, "hphl_vkdebug_enable"},
      {"vk_debug_attach", {SBType::Ptr}, SBType::Bool, "hphl_vkdebug_attach"},
      {"vk_debug_detach", {SBType::Ptr}, SBType::Void, "hphl_vkdebug_detach"},
      // ---- FFI v2: memória raw p/ interop C/Vulkan (montar structs byte a byte) ----
      // Ponteiros NÃO são gerenciados pelo GC: alloc/free manuais.
      {"mem_alloc", {SBType::Int}, SBType::Ptr, "hphl_mem_alloc"},
      {"mem_free", {SBType::Ptr}, SBType::Void, "hphl_mem_free"},
      {"mem_poke_i32", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_i32"},
      {"mem_peek_i32", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_i32"},
      {"mem_poke_u32", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_u32"},
      {"mem_peek_u32", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_u32"},
      {"mem_poke_i64", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_i64"},
      {"mem_peek_i64", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_i64"},
      {"mem_poke_ptr", {SBType::Ptr, SBType::Int, SBType::Ptr}, SBType::Void, "hphl_mem_poke_ptr"},
      {"mem_peek_u8", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_u8"},
      {"mem_poke_u8", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_u8"},
      {"mem_peek_ptr", {SBType::Ptr, SBType::Int}, SBType::Ptr, "hphl_mem_peek_ptr"},
      {"mem_peek_str", {SBType::Ptr, SBType::Int}, SBType::Str, "hphl_mem_peek_str"},
      {"mem_poke_f32", {SBType::Ptr, SBType::Int, SBType::Float}, SBType::Void, "hphl_mem_poke_f32"},
      {"mem_peek_f32", {SBType::Ptr, SBType::Int}, SBType::Float, "hphl_mem_peek_f32"},
      {"mem_poke_f64", {SBType::Ptr, SBType::Int, SBType::Float}, SBType::Void, "hphl_mem_poke_f64"},
      {"mem_peek_f64", {SBType::Ptr, SBType::Int}, SBType::Float, "hphl_mem_peek_f64"},
      {"mem_copy", {SBType::Ptr, SBType::Ptr, SBType::Int}, SBType::Void, "hphl_mem_copy"},
      {"mem_copy_off", {SBType::Ptr, SBType::Int, SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_copy_off"},
      {"mem_fill", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_fill"},
      {"mem_zero", {SBType::Ptr, SBType::Int}, SBType::Void, "hphl_mem_zero"},
      // ---- RT-005: Acessos volatile e barreiras MMIO ----
      {"mem_poke_volatile_u8", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_volatile_u8"},
      {"mem_peek_volatile_u8", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_volatile_u8"},
      {"mem_poke_volatile_u16", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_volatile_u16"},
      {"mem_peek_volatile_u16", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_volatile_u16"},
      {"mem_poke_volatile_u32", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_volatile_u32"},
      {"mem_peek_volatile_u32", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_volatile_u32"},
      {"mem_poke_volatile_u64", {SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_mem_poke_volatile_u64"},
      {"mem_peek_volatile_u64", {SBType::Ptr, SBType::Int}, SBType::Int, "hphl_mem_peek_volatile_u64"},
      {"mem_barrier", {}, SBType::Void, "hphl_mem_barrier"},
      // ---- Tensor & AI Core Builtins (AVX2 Accelerated) ----
      {"cpu_count", {}, SBType::Int, "hphl_cpu_count"},
      {"tensor_add", {SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Int}, SBType::Void, "hphl_tensor_add_f64"},
      {"tensor_sub", {SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Int}, SBType::Void, "hphl_tensor_sub_f64"},
      {"tensor_mul", {SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Int}, SBType::Void, "hphl_tensor_mul_f64"},
      {"tensor_scale", {SBType::Ptr, SBType::Float, SBType::Ptr, SBType::Int}, SBType::Void, "hphl_tensor_scale_f64"},
      {"tensor_add_bias", {SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_tensor_add_bias_f64"},
      {"tensor_transpose", {SBType::Ptr, SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_tensor_transpose_f64"},
      {"tensor_softmax", {SBType::Ptr, SBType::Ptr, SBType::Int, SBType::Int}, SBType::Void, "hphl_tensor_softmax_f64"},
      {"tensor_rmsnorm", {SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Int, SBType::Int, SBType::Float}, SBType::Void, "hphl_tensor_rmsnorm_f64"},
      {"tensor_layernorm", {SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Int, SBType::Int, SBType::Float}, SBType::Void, "hphl_tensor_layernorm_f64"},
      {"tensor_gelu", {SBType::Ptr, SBType::Ptr, SBType::Int}, SBType::Void, "hphl_tensor_gelu_f64"},
      {"tensor_conv2d", {SBType::Ptr, SBType::Ptr, SBType::Ptr, SBType::Int, SBType::Int, SBType::Int, SBType::Int}, SBType::Void, "hphl_tensor_conv2d_f64"},
      {"tensor_maxpool2d", {SBType::Ptr, SBType::Ptr, SBType::Int, SBType::Int, SBType::Int}, SBType::Void, "hphl_tensor_maxpool2d_f64"},
  };
  return table;
}

int findStdBuiltin(const std::string& name, size_t argc,
                   const std::vector<SBType>& argKinds) {
  int best = -1;
  int bestScore = -1;
  const auto& table = stdBuiltinTable();
  for (size_t i = 0; i < table.size(); i++) {
    const StdBuiltin& b = table[i];
    if (name != b.name || argc != b.params.size() || argc != argKinds.size())
      continue;
    bool ok = true;
    int exact = 0;
    for (size_t p = 0; p < argc && ok; p++) {
      SBType a = argKinds[p], f = b.params[p];
      if (a == f) {
        exact++;
      } else if ((f == SBType::Int && a == SBType::Int64) || (f == SBType::Int64 && a == SBType::Int)) {
        exact++;
      } else if (f == SBType::Float && (a == SBType::Int || a == SBType::Int64)) {
        // promoção int → double
      } else if ((f == SBType::Int || f == SBType::Int64) && a == SBType::Bool) {
        exact++; // bool é i8/i64 na prática
      } else if (f == SBType::List && a == SBType::List) {
        exact++;
      } else if (f == SBType::Ptr && (a == SBType::Int || a == SBType::Int64)) {
        // Ptr (handle de 8 bytes) pode vir de um int literal (cast implícito
        // do codegen via Movq Imm em %rcx). Conta como match exato.
        exact++;
      } else if (f == SBType::Ptr && a == SBType::Str) {
        // FFI v2: string (char*) passada como ptr (ex.: nomes de extensão
        // Vulkan em arrays de char*). O valor char* vai by value.
        exact++;
      } else if ((f == SBType::Int || f == SBType::Int64) && a == SBType::Ptr) {
        // int retornado por mutex_new() usado como int é razoável (truncado)
        exact++;
      } else {
        ok = false;
      }
    }
    if (!ok) continue;
    if (exact > bestScore) {
      bestScore = exact;
      best = (int)i;
    }
  }
  return best;
}

} // namespace hphl
