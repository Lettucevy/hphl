/* =========================================================================
 * core/base.c — Núcleo mínimo zero-dependências do runtime HP-HL (v2 BIN-001)
 *
 * Contém apenas primitivas de console, args, ABI, hooks modulares, checagens
 * de runtime (bounds/overflow/panic/assert), exceções (try/throw), math e
 * clock. ZERO dependências de GC, coleções, concorrência, strings ou crash
 * dump — permitindo que executáveis mínimos (hello.exe --release) linkem
 * apenas este TU (~1 KB) e fiquem abaixo de 30 KB no Windows.
 * ========================================================================= */

char** hphl_argv = NULL;
int hphl_argc = 0;

void hphl_init_args(int argc, char** argv) {
  hphl_argc = argc;
  hphl_argv = argv;
}

/* COMPAT-2 (Sprint 4): versão estável de ABI do runtime.
 * Bump major (100 → 200, etc.) para mudanças incompatíveis. */
int hphl_runtime_abi_version(void) { return HPHL_RUNTIME_ABI_VERSION; }

/* BIN-001: hooks opcionais de subsistemas (nulos até que o módulo seja
 * inicializado, evitando acoplamento de link em executáveis mínimos). */
void (*hphl_dbg_exc_report_hook)(int cod, const char* msg) = NULL;
void (*hphl_dbg_reg_thread_hook)(unsigned long tid, const char* name) = NULL;
void (*hphl_gc_ext_root_scanner_hook)(int (*visit)(void*, void*), void* ud) = NULL;
void (*hphl_telemetry_gc_hook)(long long* colls, long long* freed) = NULL;
int  (*hphl_telemetry_scratch_hook)(void) = NULL;
void* (*hphl_scratch_alloc_hook)(size_t n) = NULL;
void (*hphl_telemetry_task_hook)(int* workers, unsigned long long* tid, const void** tfn, int* pending) = NULL;
void (*hphl_gc_native_enter_hook)(void) = NULL;
void (*hphl_gc_native_leave_hook)(void) = NULL;
void (*hphl_gc_safepoint_hook)(void) = NULL;
volatile int hphl_gc_stw_flag = 0;
void (*hphl_software_crash_hook)(const char* cls, const char* custom_msg, const void* caller_pc) = NULL;

void hphl_gc_safepoint_slow(void) {
  if (hphl_gc_safepoint_hook) hphl_gc_safepoint_hook();
}

const char* g_err_file_ptr = NULL;
int* g_err_line_ptr = NULL;

static inline void hphl_maybe_report_software_crash(const char* cls, const char* msg, const void* pc) {
  if (hphl_software_crash_hook) hphl_software_crash_hook(cls, msg, pc);
}

/* ---- Localização de erro (linha corrente) ---- */
void hphl_err_set_location(const char* file, int line) {
  (void)file;
  if (g_err_line_ptr) *g_err_line_ptr = line;
}

void hphl_err_clear_location(void) {
  if (g_err_line_ptr) *g_err_line_ptr = 0;
}

const char* hphl_err_where(void) {
  static __thread char buf[600];
  buf[0] = '\0';
  if (!g_err_file_ptr || !g_err_line_ptr) return buf;
  int line = *g_err_line_ptr;
  if (!g_err_file_ptr[0] || line <= 0) return buf;
  snprintf(buf, sizeof buf, " (%s:%d)", g_err_file_ptr, line);
  return buf;
}

/* ---- Impressão no console ---- */
static void hphl_print_core(const char* fmt, long long v) {
  printf(fmt, v);
}

void hphl_print_int(long long v) {
  hphl_print_core("%lld", v);
  fflush(stdout);
}

void hphl_print_uint(unsigned long long v) {
  printf("%llu", v);
  fflush(stdout);
}

void hphl_print_float(double v) {
  printf("%g", v);
  fflush(stdout);
}

void hphl_print_bool(int b) {
  printf(b ? "true" : "false");
  fflush(stdout);
}

void hphl_print_char(int c) {
  printf("%c", (char)c);
  fflush(stdout);
}

void hphl_print_string(const char* s) {
  if (!s) s = "(null)";
  printf("%s", s);
  fflush(stdout);
}

/* ---- Math / Clock / Comparação de strings ---- */
double hphl_sin(double v) { return sin(v); }
double hphl_cos(double v) { return cos(v); }
double hphl_tan(double v) { return tan(v); }
double hphl_tanh(double v) { return tanh(v); }
double hphl_asin(double v) { return asin(v); }
double hphl_acos(double v) { return acos(v); }
double hphl_atan(double v) { return atan(v); }
double hphl_atan2(double y, double x) { return atan2(y, x); }
double hphl_log(double v) { return log(v); }
double hphl_log2(double v) { return log2(v); }
double hphl_exp(double v) { return exp(v); }
double hphl_exp2(double v) { return exp2(v); }
double hphl_trunc(double v) { return trunc(v); }
double hphl_abs_f64(double v) { return v < 0 ? -v : v; }
int64_t hphl_abs_i64(int64_t v) { return v < 0 ? -v : v; }
double hphl_pow(double b, double e) { return pow(b, e); }

int64_t hphl_clock_ns(void) {
#ifdef _WIN32
  static volatile LONG freq_once = 0;
  static double ns_per_tick = 0.0;
  if (freq_once == 0) {
    if (InterlockedCompareExchange(&freq_once, 1, 0) == 0) {
      LARGE_INTEGER f;
      QueryPerformanceFrequency(&f);
      ns_per_tick = 1e9 / (double)f.QuadPart;
      _ReadWriteBarrier();
    } else {
      while (ns_per_tick == 0.0) SwitchToThread();
    }
  }
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (int64_t)((double)t.QuadPart * ns_per_tick);
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
#endif
}

int64_t hphl_str_eq(const char* a, const char* b) {
  if (a == b) return 1;
  if (!a) a = "";
  if (!b) b = "";
  if (a[0] != b[0]) return 0;
  return strcmp(a, b) == 0 ? 1 : 0;
}

int64_t hphl_str_cmp(const char* a, const char* b) {
  if (a == b) return 0;
  if (!a) a = "";
  if (!b) b = "";
  int r = strcmp(a, b);
  return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

/* ---- Checagens de runtime (bounds, overflow, div0, match, panic, assert) ---- */
void hphl_bounds_check(long long index, long long size) {
  if (index < 0 || index >= size) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m, "Indice %lld fora dos limites do array (tamanho %lld)%s",
             index, size, hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_report_dbg_exc(1, m);
    hphl_maybe_report_software_crash("BOUNDS_ERROR", m, caller_pc);
    exit(1);
  }
}

void hphl_overflow_check(long long v, long long min, long long max) {
  if (v < min || v > max) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m,
             "overflow em operacao inteira (valor %lld fora de [%lld, %lld])",
             v, min, max);
    fprintf(stderr, "hphl: %s\n", m);
    hphl_report_dbg_exc(3, m);
    hphl_maybe_report_software_crash("OVERFLOW_ERROR", m, caller_pc);
    exit(1);
  }
}

void hphl_float_overflow_check(double* v) {
  if (isinf(*v) || isnan(*v)) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m, "overflow em operacao float (valor %s)",
             isinf(*v) ? (copysign(1.0, *v) > 0 ? "+inf" : "-inf") : "NaN");
    fprintf(stderr, "hphl: %s\n", m);
    hphl_report_dbg_exc(4, m);
    hphl_maybe_report_software_crash("OVERFLOW_ERROR", m, caller_pc);
    exit(1);
  }
}

void hphl_divide_by_zero(void) {
  const void* caller_pc = __builtin_return_address(0);
  char m[256];
  snprintf(m, sizeof m, "panic: DivisaoPorZero: divisor e zero%s", hphl_err_where());
  fprintf(stderr, "hphl: %s\n", m);
  hphl_report_dbg_exc(5, "DivisaoPorZero: divisor e zero");
  hphl_maybe_report_software_crash("DIVIDE_BY_ZERO", m, caller_pc);
  exit(1);
}

void hphl_match_fail(void) {
  const void* caller_pc = __builtin_return_address(0);
  const char* m = "match nao correspondeu a nenhum braco";
  fprintf(stderr, "hphl: %s\n", m);
  hphl_report_dbg_exc(6, m);
  hphl_maybe_report_software_crash("MATCH_FAILED", m, caller_pc);
  exit(1);
}

void hphl_panic(const char* msg) {
  const void* caller_pc = __builtin_return_address(0);
  char m[512];
  const char* paren = msg ? strrchr(msg, '(') : NULL;
  int hasLoc = (paren != NULL && strchr(paren, ':') != NULL);
  if (hasLoc) {
    snprintf(m, sizeof m, "panic: %s", msg ? msg : "(sem mensagem)");
  } else {
    snprintf(m, sizeof m, "panic: %s%s", msg ? msg : "(sem mensagem)", hphl_err_where());
  }
  fprintf(stderr, "hphl: %s\n", m);
  hphl_report_dbg_exc(7, m);
  const char* cls = "PANIC";
  if (msg && strncmp(msg, "NullReferenceError", 18) == 0) {
    cls = "NULL_DEREF";
  } else if (msg && strncmp(msg, "DivisaoPorZero", 14) == 0) {
    cls = "DIVIDE_BY_ZERO";
  } else if (msg && strncmp(msg, "IndexOutOfBounds", 16) == 0) {
    cls = "BOUNDS_ERROR";
  } else if (msg && strncmp(msg, "throw sem 'catch'", 17) == 0) {
    cls = "UNHANDLED_THROW";
  }
  hphl_maybe_report_software_crash(cls, m, caller_pc);
  exit(1);
}

void hphl_assert(long long cond, const char* msg) {
  if (!cond) {
    const void* caller_pc = __builtin_return_address(0);
    char m[512];
    snprintf(m, sizeof m, "assert falhou: %s%s", msg ? msg : "(sem mensagem)", hphl_err_where());
    fprintf(stderr, "hphl: %s\n", m);
    hphl_report_dbg_exc(8, m);
    hphl_maybe_report_software_crash("ASSERT_FAILED", m, caller_pc);
    exit(1);
  }
}

/* ---------------------------------------------------------------------------
 * Exceções do backend LLVM IR / multi-backend (C9): try/throw com cadeia de
 * handlers por thread.
 * ------------------------------------------------------------------------ */
typedef struct HphlExc {
  uint64_t rip;            /* 0x00: continuação do hphl_exc_begin no caller */
  uint64_t rsp;            /* 0x08: RSP do caller no momento do call */
  uint64_t rbp;            /* 0x10: RBP do caller (frame pointer) */
  struct HphlExc* prev;    /* 0x18: handler externo (cadeia TLS) */
  void* payload;           /* 0x20: valor do throw corrente */
  uint64_t rbx;            /* 0x28: callee-saved GPRs (BUG-V2-030 / CG-007) */
  uint64_t r12;            /* 0x30 */
  uint64_t r13;            /* 0x38 */
  uint64_t r14;            /* 0x40 */
  uint64_t r15;            /* 0x48 */
  uint64_t rsi;            /* 0x50 (Win64 callee-saved) */
  uint64_t rdi;            /* 0x58 (Win64 callee-saved) */
  uint64_t xmm[20];        /* 0x60: xmm6..xmm15 (Win64 callee-saved, 10x16B) */
  jmp_buf jb;              /* fallback setjmp/longjmp para arch não-x86 */
} HphlExc;

_Thread_local static HphlExc* hphl_exc_current = NULL;

void* hphl_exc_new(void) {
  HphlExc* e = (HphlExc*)calloc(1, sizeof(HphlExc));
  if (!e) {
    fprintf(stderr, "hphl: out of memory em hphl_exc_new\n");
    exit(1);
  }
  return e;
}

void hphl_exc_free(void* p) { free(p); }

void hphl_exc_push(void* p) {
  HphlExc* e = (HphlExc*)p;
  e->prev = hphl_exc_current;
  hphl_exc_current = e;
}

void hphl_exc_end(void* p) {
  HphlExc* e = (HphlExc*)p;
  if (hphl_exc_current == e) hphl_exc_current = e->prev;
}

void* hphl_exc_payload(void* p) { return ((HphlExc*)p)->payload; }

#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
__attribute__((naked)) int hphl_exc_begin(void* rec) {
  __asm__ volatile(
    "movq %rcx, %r11\n\t"
    "movq %rbp, 16(%r11)\n\t"
    "leaq 8(%rsp), %rax\n\t"
    "movq %rax, 8(%r11)\n\t"
    "movq (%rsp), %rax\n\t"
    "movq %rax, 0(%r11)\n\t"
    "movq %rbx, 40(%r11)\n\t"
    "movq %r12, 48(%r11)\n\t"
    "movq %r13, 56(%r11)\n\t"
    "movq %r14, 64(%r11)\n\t"
    "movq %r15, 72(%r11)\n\t"
    "movq %rsi, 80(%r11)\n\t"
    "movq %rdi, 88(%r11)\n\t"
    "movups %xmm6,  96(%r11)\n\t"
    "movups %xmm7,  112(%r11)\n\t"
    "movups %xmm8,  128(%r11)\n\t"
    "movups %xmm9,  144(%r11)\n\t"
    "movups %xmm10, 160(%r11)\n\t"
    "movups %xmm11, 176(%r11)\n\t"
    "movups %xmm12, 192(%r11)\n\t"
    "movups %xmm13, 208(%r11)\n\t"
    "movups %xmm14, 224(%r11)\n\t"
    "movups %xmm15, 240(%r11)\n\t"
    "xorl %eax, %eax\n\t"
    "retq"
  );
}
__attribute__((naked)) void hphl_exc_restore(void* rec) {
  __asm__ volatile(
    "movq %rcx, %r11\n\t"
    "movups 96(%r11),  %xmm6\n\t"
    "movups 112(%r11), %xmm7\n\t"
    "movups 128(%r11), %xmm8\n\t"
    "movups 144(%r11), %xmm9\n\t"
    "movups 160(%r11), %xmm10\n\t"
    "movups 176(%r11), %xmm11\n\t"
    "movups 192(%r11), %xmm12\n\t"
    "movups 208(%r11), %xmm13\n\t"
    "movups 224(%r11), %xmm14\n\t"
    "movups 240(%r11), %xmm15\n\t"
    "movq 88(%r11), %rdi\n\t"
    "movq 80(%r11), %rsi\n\t"
    "movq 72(%r11), %r15\n\t"
    "movq 64(%r11), %r14\n\t"
    "movq 56(%r11), %r13\n\t"
    "movq 48(%r11), %r12\n\t"
    "movq 40(%r11), %rbx\n\t"
    "movq 16(%r11), %rbp\n\t"
    "movq 8(%r11), %rsp\n\t"
    "movq 0(%r11), %r11\n\t"
    "movq $1, %rax\n\t"
    "jmpq *%r11"
  );
}
#elif (defined(__x86_64__) || defined(__amd64__))
__attribute__((naked)) int hphl_exc_begin(void* rec) {
  __asm__ volatile(
    "movq %rdi, %r11\n\t"
    "movq %rbp, 16(%r11)\n\t"
    "leaq 8(%rsp), %rax\n\t"
    "movq %rax, 8(%r11)\n\t"
    "movq (%rsp), %rax\n\t"
    "movq %rax, 0(%r11)\n\t"
    "movq %rbx, 40(%r11)\n\t"
    "movq %r12, 48(%r11)\n\t"
    "movq %r13, 56(%r11)\n\t"
    "movq %r14, 64(%r11)\n\t"
    "movq %r15, 72(%r11)\n\t"
    "xorl %eax, %eax\n\t"
    "retq"
  );
}
__attribute__((naked)) void hphl_exc_restore(void* rec) {
  __asm__ volatile(
    "movq %rdi, %r11\n\t"
    "movq 72(%r11), %r15\n\t"
    "movq 64(%r11), %r14\n\t"
    "movq 56(%r11), %r13\n\t"
    "movq 48(%r11), %r12\n\t"
    "movq 40(%r11), %rbx\n\t"
    "movq 16(%r11), %rbp\n\t"
    "movq 8(%r11), %rsp\n\t"
    "movq 0(%r11), %r11\n\t"
    "movq $1, %rax\n\t"
    "jmpq *%r11"
  );
}
#else
int hphl_exc_begin(void* rec) {
  HphlExc* e = (HphlExc*)rec;
  return setjmp(e->jb);
}
void hphl_exc_restore(void* rec) {
  HphlExc* e = (HphlExc*)rec;
  longjmp(e->jb, 1);
}
#endif

void hphl_throw(void* payload) {
  HphlExc* e = hphl_exc_current;
  if (!e) {
    const void* caller_pc = __builtin_return_address(0);
    char m[256];
    snprintf(m, sizeof m, "throw sem 'catch' ativo%s", hphl_err_where());
    fprintf(stderr, "hphl: throw sem 'catch' ativo\n");
    hphl_report_dbg_exc(9, m);
    hphl_maybe_report_software_crash("UNHANDLED_THROW", m, caller_pc);
    exit(1);
  }
  e->payload = payload;
  hphl_exc_current = e->prev;
  hphl_exc_restore(e);
  fprintf(stderr, "hphl: hphl_exc_restore retornou (nao deveria)\n");
  exit(1);
}

void* hphl_box_i64(long long v) {
  void* p = malloc(8);
  if (!p) {
    fprintf(stderr, "hphl: out of memory em hphl_box_i64\n");
    exit(1);
  }
  *(long long*)p = v;
  return p;
}
