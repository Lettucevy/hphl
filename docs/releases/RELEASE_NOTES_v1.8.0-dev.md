# HP-HL `1.8.0-dev` — Pre-Release Notes

**Release Tag:** `v1.8.0-dev`  
**Date:** 2026-12-09  
**Compiler Version:** `1.8.0-dev` ([`compiler/src/version.h`](../../compiler/src/version.h))  
**Runtime ABI Version:** `200` ([`runtime/VERSION`](../../runtime/VERSION))  
**Stability Classification:** **EXPERIMENTAL PRE-RELEASE — NOT FOR PRODUCTION USE**

> [!WARNING]
> **OPERATING LIMITATION — DO NOT DEPLOY IN PRODUCTION**
>
> `1.8.0-dev` is an **engineering pre-release** capturing the major v2 architecture, generational GC (`ABI 200`), C-default native ABI, unboxed value types, and soundness upgrades. Because the language is still under active, continuous evolution toward `2.0.0`, **source compatibility, binary ABI (`200`), CLI flags, and standard library APIs are NOT frozen**.
>
> Use `1.8.0-dev` strictly for evaluation, prototyping, benchmarking, compiler research, and feedback.

---

## 1. Executive Summary

`1.8.0-dev` represents a complete generational leap over `1.0.0`. Every major subsystem of the compiler (`hphlc`), runtime (`libhphl_rt.a`), and self-hosted compiler (`selfhost/`) has been redesigned around four pillars:

1. **Deterministic C-First Native ABI:** All `struct` types use C layout by default; scalar types (`int`/`float` 4B, `double` 8B, unsigned `char` 1B), `union`, bitfields, `[[packed]]`, `[[alignas(N)]]`, struct-by-value (`sret`), varargs `...`, calling conventions, and `libclang` bindgen are verified against real GCC-compiled C libraries.
2. **Generational GC & Runtime ABI `200`:** Lean 8-byte GC object header (supporting up to 1,048,575 classes), `O(young + remembered)` Minor GC, cooperative STW safepoints, incremental Major GC (`gc_step_us`), thread-local roots, and Small String Optimization (SSO ≤ 23 bytes).
3. **Zero-Cost Unboxed Types & Lean Binaries:** Unboxed `Span<T>`, niche-optimized `Option<T>` / `Result<T, E>`, unboxed rich enums and tuples, interprocedural escape analysis, HIR inlining/devirtualization, and `--release` dead-stripping (cutting minimal executables by ~95%).
4. **Type-System Soundness & v2 Ergonomics:** First-class enums (`enum E : u8`, `FromInt`, `FromString`, methods, `derive Equatable`/`Comparable`), `?` try operator, Maranget match exhaustiveness, container invariance, strict integer narrowing, `const`/`comptime` CTFE, `defer` unwinding, struct operator overloading, and native SwissTable `set<T>` / typed `map<K, V>`.

---

## 2. Breaking Changes from `1.0.0`

> [!CAUTION]
> **ABI & Source Breakage:** Binaries and object files compiled with `1.0.0` (`ABI 100`) are **incompatible** with `1.8.0-dev` (`ABI 200`). The runtime aborts at startup on ABI mismatch.

| Area | `1.0.0` Behavior | `1.8.0-dev` Behavior | Migration |
| :--- | :--- | :--- | :--- |
| **Runtime ABI** | `100` (16B GC header) | `200` (8B GC header) | Recompile all modules and runtime libraries |
| **Enum Typing** | `E.A` typed as `int` | `E.A` has distinct type `E` | Use `(int)e`, `(E)n`, or `E.FromInt(n)` |
| **Enum `print` / `toString`** | Printed integer tag | Prints variant name | Cast `(int)e` for numeric tag |
| **Rich Enum `==` / `!=`** | Compared tag only | Compile error unless `derive Equatable` | Add `derive Equatable` or use `match` |
| **`struct` Layout** | 8B slot layout unless `[layout(C)]` | C layout by default (`int`/`float` = 4B) | Check FFI offsets with `sizeof`/`offsetof` |
| **Narrowing Conversions** | Implicit narrowing allowed in places | Strict narrowing errors (`i64` → `i32`, etc.) | Insert explicit cast `(i32)x` |
| **Match Exhaustiveness** | Non-exhaustive matches could pass | Compile error (Maranget check) | Cover all variants or add `_ => { }` |
| **Container Invariance** | Covariant `list<T>` in some contexts | Invariant `list<T>` | Match exact element type |

See [`COMPAT.md`](../../COMPAT.md) and [`docs/migration.md`](../migration.md) for mechanical migration checklists.

---

## 3. Verification Status at `1.8.0-dev`

| Verification Gate | Status | Notes |
| :--- | :--- | :--- |
| **Selfhost 3-Stage Bootstrap** | Verified | Bit-for-bit convergence (`stage2.s == stage3.s`), 45-target E2E parity |
| **Native C ABI E2E (`ABI-010`)** | Verified | Verified against GCC-compiled `c_probe.c` (x64 & LLVM) |
| **ProkionEngine Validation Harness** | Verified | 110/110 debug checks + 20/20 release checks (x64 & LLVM) |
| **Showcase Game Final Gate (`SH-003`)** | **Open** | Required before freezing `2.0.0` |

---

## 4. Known Limitations & Open Items

- **API/Syntax Volatility:** Features marked *Experimental* in the [Stability Matrix](../index.md#stability-matrix-by-subsystem) may change signature or semantics before `2.0.0`.
- **Rich-Enum Inspector Reflection:** Rich enums are currently omitted from runtime Inspector reflection (scope decision open in [`docs/v2-status.md`](../v2-status.md)).
- **No Pre-Built Installers in Repo:** Build `hphlc` from source following [`docs/installation.md`](../installation.md).
- **Bug Reporting:** Include `hphlc --version`, backend (`x64` or `llvm`), optimization flags, minimal reproducer, and `crash.log` (see [`docs/CRASH_CONTAINMENT.md`](../CRASH_CONTAINMENT.md)).
