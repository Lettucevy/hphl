# HP-HL v2 — Status and Living Backlog (`1.8.0-dev` Pre-Release)

> [!WARNING]
> **EXPERIMENTAL PRE-RELEASE (`1.8.0-dev`):** Not ready for production. See [`releases/RELEASE_NOTES_v1.8.0-dev.md`](releases/RELEASE_NOTES_v1.8.0-dev.md) for the operating envelope and breaking changes.

**Status:** in progress (`1.8.0-dev` pre-release).  
**Release date:** none — there is no ETA.  
**Release criterion:** v2 ships when **ProkionEngine is ready**. The engine is
the validation harness; the selfhost follows and must stay byte-identical.

**Release process:** while the work is on `dev-v2`, **nothing is pushed**. The
user gives the signal when ProkionEngine is ready; only then do we prepare the
release and merge `dev-v2` → `main`. Until that signal, every change stays
local and the backlog keeps moving.

This page is the canonical backlog for v2. It is a **living document**, not a
fixed scope:

- New items are added whenever a gap is found (compiler, docs, selfhost or
  engine migration).
- An item is marked **Done** only when it is implemented, covered by tests on
  x64 and LLVM, and — for language changes — implemented by the selfhost too.
- **Open** and **Needs decision** mean "not done yet", not "permanently out of
  scope". Any item can move to Done in a later drop.

When adding an item, give it a status and a one-line note; link to
[`known_issues.md`](known_issues.md) when there is a workaround or a detailed
diagnosis, and see [`reference/abi.md`](reference/abi.md) for the Native C-ABI &
layout specification and [`reference/architecture.md`](reference/architecture.md)
for backend & selfhost parity.
The compatibility policy and migration guide live in [`COMPAT.md`](../COMPAT.md).

## Done

| Item | Notes |
|---|---|
| Enum is a real type | `E.A` has type `E`; no implicit `int` ↔ enum conversion in either direction. |
| Explicit conversions | `(int)e` for simple enums; rich enum → `int` is an error. `E.FromInt(n)` returns `Option<E>`. |
| Equality | `==`/`!=` only between values of the same enum. |
| Ordering | `<`, `>`, `<=`, `>=` only between the same enum and only with `derive Comparable`. |
| Arithmetic on enums | `+`, `-`, `*`, `/`, `++`/`--`, `~` and unary negation are compile errors; cast to `int` first. |
| `switch` | Accepts a simple enum subject; `case` labels accept an integer tag or `Enum.Variant` / `Mod.Enum.Variant`; cross-enum, unknown-variant and enum-on-int labels are errors. Duplicate labels (same resolved value, including aliases and `case 0:` + `case Dia.SEG:`) are a compile error in both compilers. Rich enums are rejected (use `match`). Regression: `tests/positive/switch_enum_names.hphl` + 2 duplicate-label negatives. |
| `print`/`toString`/concatenation | Render the **variant name** (D4). Aliases render the first name; rich enums ignore the payload. |
| Layout and GC | Simple enum in `layout(C)` is i32 (4 bytes) and is not a GC pointer; a rich enum is a GC pointer and is forbidden as a `layout(C)` field. |
| Debugger | DAP formats enum values by variant name. |
| Reflection | `VarGetI`/`VarSetI` (kind 8) work via explicit int ↔ enum conversion; rich enums stay out of the Inspector. |
| Diagnostics | Duplicate variant names are a compile error; negative values (`Erro = -1`) are accepted. |
| Enum constant values | A variant value is an integer constant expression: literals, unary `-`/`~`, `+ - * / %`, `& | ^ << >>`, parentheses, and references to **earlier** variants of the same enum (`B = A + 1`). Calls, variables, floats, division by zero and forward references are compile errors. The selfhost parses shifts and evaluates the same forms. Regression: `tests/positive/enum_const_values.hphl` + 5 negatives; the positive is in the e2e corpus. |
| Enum syntax and base types | `enum E : <int-type>` (`u8`, `i16`, `i32`, `i64`, `byte`, etc.) is fully supported for simple enums; base type widths are enforced in layouts and constants. Nested enums and generic enums remain compile errors; `internal enum` is enforced (visible only inside its module); top-level `private`/`protected` enums are errors. |
| Cast in `return` | `return (int)e;` was parsed as a tuple literal and failed. The parser now only treats `return (...)` as a tuple when a top-level comma is present. Regression: `tests/positive/internal_enum.hphl`. |
| Surface `(E)n` cast | `(Dia)n` and `Mod.Dia.n` parse and convert an integer to a **simple** enum; `(Dia)d` (same enum) is a no-op. `(T)(expr)` is a cast only when `T` is declared in the file, so `(f)(2)` still calls a function value. Rejected: rich enum ↔ number, enum ↔ float/double, enum ↔ different enum, class from a non-reference, unknown target type. Regression: `tests/positive/cast_enum_surface.hphl` + 6 negatives. The resolved cast target is stored in the AST so the LLVM backend uses the enum's integer type (it previously emitted `ptr`). Selfhost implements the same rules. |
| Engine migration | ProkionEngine migrated to v2 typing and is the validation harness (110/110 checks in `--debug`/default + 20/20 `--release` LLVM & x64). |
| Selfhost parity & module visibility | Selfhost compiles under v2, enforces module visibility (`internal` functions, globals, classes/structs, enums, methods; top-level `private`/`protected` enum rejected), runtime ABI `200` verification, and Phase 4 features (`[[...]]` attributes, enum methods, struct operators + struct literals, `set<T>` + typed `map<K,V>`, `const`/`comptime`/`static_assert`, `defer`, container invariance, match exhaustiveness). Byte-identical e2e on 45 targets (35 positive + 10 negative), verified on the self-compiled stage-2 binary (`sh2.exe`), with bit-for-bit 3-stage bootstrap fixed point (`stage2.s == stage3.s`). |
| E2E harness | The selfhost driver now exits non-zero on semantic errors or a missing source (it returned 0 before). The e2e also removes the previous `selfhost_demo.s` before each target, so a failed compile cannot reuse the previous target's assembly. |
| Documentation | `COMPAT.md` policy + migration guide and the enum section in the language reference. |
| Struct-field patterns | Found while bringing the selfhost to parity: `HirLoadAt` now reads fields/elements at the type width instead of always 8 bytes. Regression: `tests/positive/struct_pattern_fields.hphl`. |
| Rich-enum value equality | Structural equality (tag + payload fields) implemented via `derive Equatable`. Comparing rich enums without `derive Equatable` is a compile error (`tests/negative/rich_enum_eq_no_derive.hphl`). Regression: `tests/positive/rich_enum_eq.hphl`. |
| `derive Equatable` on enums | Supported on simple and rich enums (both prefix `derive Equatable enum E` and postfix `enum E derive Equatable`). Synthesizes structural equality match helpers. |
| GC thread safety | GC roots and mark stack are thread-local (`HPHL_THREAD_LOCAL`) registered in coordinator list under lock. Locks (`lock (this)`) no longer flag GC allocations. `threads.hphl` passes on x64 and LLVM. |
| Enum in `extern`/FFI | Simple enums (`enum E` or `enum E : <int-type>`) are accepted as parameters and return types in `extern` functions, passed/returned at the width of their base type (default `i32`). Rich enums (with payloads) remain strictly rejected. Regression: `tests/positive/enum_base_type.hphl`, `tests/negative/erro_enum_base_type.hphl`. |
| Contextual scalar & C aliases | `i8`..`i64`, `f32`, `f64`, `byte`, `usize`, `isize`, `c_char`, `c_short`, `c_int`, `c_long`, `c_size_t`, etc. implemented as built-in contextual types in `hphlc` and `selfhost`. |
| Struct C layout by default | All `struct` declarations default to C layout (`isLayoutC = true`), packing primitive fields at their natural C alignment and sizes (`int`/`float` 4B, `char`/`bool` 1B). GC recursively traces managed reference fields inside structs. Exact-byte struct copying supported in codegen. |
| sizeof, alignof, offsetof | Compile-time operators `sizeof(T)`, `alignof(T)`, and `offsetof(T, member)` supported across primitive types, enums, structs, and arrays on x64 and LLVM. |
| char unsigned | `char` is consistently unsigned (`0..255`) across all backends (`movzbl` on x64, zext on LLVM). Regression: `tests/positive/char_unsigned.hphl`. |
| Enum string serialization & names | `Enum.FromString(s)` (returns `Option<E>`), `e.Name()`, `e.ToString()`, and `Enum.Names()` (returns `string[N]`). Works across simple and rich enums (rich enums rejected on `FromString`). Regression: `tests/positive/enum_serialization.hphl`, `tests/negative/erro_enum_from_string_rich.hphl`. |
| Operator `?` (Try operator) | Error and absence propagation on `Option<T>` and `Result<T, E>`. Unwraps on success; returns early on `None` or `Err(e)` with semantic type checks and parity on x64 and LLVM backends. Regression: `tests/positive/try_operator.hphl`, `tests/negative/erro_try_err_mismatch.hphl`. |
| Struct by value in `extern` (`ABI-001`) | Passing and returning C structs by value in `extern` declarations with register classification (scalar passing/returning in registers for size ≤ 8B; reference/hidden `sret` pointer for size > 8B, matching Microsoft x64 / System V C ABI). GC references inside structs are rejected. Regression: `tests/positive/abi_struct_by_val.hphl`, `tests/negative/erro_abi_struct_gc.hphl`. |
| C Varargs `...` (`ABI-004`) | Calling variadic C functions (`printf`, `snprintf`, etc.) with `...` in `extern` declarations, minimum arity check (`argc >= fixed`), standard C argument promotions (float→double, small ints→i32), shadow registers on x64 and callee signature in LLVM. Regression: `tests/positive/abi_varargs.hphl`, `tests/negative/erro_varargs_non_extern.hphl`. |
| Explicit Calling Conventions (`ABI-008`) | Attributes `[[cdecl]]`, `[[stdcall]]`, `[[fastcall]]`, `[[win64]]`/`[[ms_abi]]`, `[[sysv64]]`/`[[sysv_abi]]` parsed on functions and `extern` blocks, emitted in LLVM IR and x64 codegen with cross-target fallback. Regression: `tests/positive/abi_calling_conv.hphl`. |
| Bindgen via libclang (`ABI-009`) | `tools/hphl-bindgen/hphl_bindgen.py` parses C headers via libclang AST to generate `extern` blocks, `[layout(C)]` structs, `union`, bitfields, calling conventions, and compile-time layout sanity `static_assert` assertions. Regression: `tests/positive/bindgen_generated.hphl`. |
| Native C ABI Verification (`ABI-010`) | Binary-level C ABI compatibility test suite compiling native C dynamic library with GCC (`tests/native_abi/c_probe.c`), verifying exact layout, scalar and large `sret` struct returns, bitfields, unions, varargs, and trampolined callbacks. Regression: `tests/positive/abi_c_native_e2e.hphl`. |
| Generational GC & Runtime ABI `200` (`GC-001`..`007`) | True `O(young + remembered)` Minor GC, cooperative STW safepoints, incremental Major GC (`gc_step_us`), background TLAB pre-zeroing & concurrent free, dynamic page/class tables (1M classes), 8B GC header, ABI `200`. |
| Unboxed Value Types & Escape Analysis (`MEM-001`..`009`) | Unboxed `Span<T>`, niche-optimized `Option<T>`/`Result<T, E>`, unboxed rich enums & tuples, stack FFI returns, zero-alloc stateless closures, shadow-stack elision, interprocedural escape analysis + static non-escape for `arena`/`scratch`/`Span`. |
| Codegen Optimizations & Lean Binaries (`CG-001`..`007`, `BIN-001`..`003`) | Inline bounds checks, LLVM attributes/TBAA/`internal` linkage, interprocedural param attr deduction, HIR inlining + devirtualization, x64 peephole/regalloc fixes, modular `libhphl_rt.a` + `--gc-sections`/`--release`/`--cpu=x86-64-v2` (`hello.exe` 23.5 KB, `-95.5%`). |
| V2 Language & Soundness (`EDGE-001`..`007`, `LANG-V2-001`..`005`) | Maranget match exhaustiveness, recursive FFI validation, container invariance, strict integer narrowing & `ptr`, sound return/uninit/null dataflow, complete `defer` unwinding, struct operator overloading, methods in `enum` (instance & `static`), `const`/`comptime` CTFE + `.rodata`, codegen attributes (`[[inline]]`/`[[likely]]`/`[[noreturn]]`/`[[nodiscard]]`...), native SwissTable `set<T>` + typed `map<K, V>`. |
| High-Performance Runtime (`RT-V2-001`..`006`) | Lock-free Chase-Lev work-stealing deque + POSIX parity, inline `list<T>` fast-path + contiguous `list<PodStruct>` / zero-copy `Span<PodStruct>`, `O(1)` string length + `.rodata` interning + multi-concat `hphl_str_concat_n`, Win64 64-bit `SOCKET` + thread-safe `getaddrinfo` + IOCP/epoll hardening. |

## Open

| Item | Notes |
|---|---|
| Showcase game final validation (`SH-003`) | Compiler, runtime, selfhost (3-stage fixed point), and ProkionEngine (`110/110` debug + `20/20` release) are green. Final v2 release tag & `dev-v2` → `main` merge await completion of the Showcase Game. |

## Needs decision — scope

| Item | Notes |
|---|---|
| Rich-enum reflection in the Inspector | Rich enums are currently omitted. Decide whether the Inspector should show the variant name and payload. |

---

_Last updated: 2026-12-09 (`1.8.0-dev`)._
