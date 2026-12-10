# HP-HL

<p align="center">
  <img src="assets/banner.png" alt="HP-HL Banner" width="100%">
</p>

<p align="center">
  <b>High Performance and High Level Programming Language</b><br>
  Compiled directly to native machine code with zero-cost abstractions, multi-paradigm memory policies, deterministic C-ABI interop, and native concurrency.
</p>

<p align="center">
  <a href="docs/releases/RELEASE_NOTES_v1.8.0-dev.md"><img src="https://img.shields.io/badge/version-1.8.0--dev%20(pre--release)-orange.svg" alt="Version 1.8.0-dev Pre-Release"></a>
  <img src="https://img.shields.io/badge/status-experimental%20%7C%20not%20for%20production-red.svg" alt="Experimental - Not for Production">
  <a href="docs/reference/abi.md"><img src="https://img.shields.io/badge/runtime%20ABI-200-purple.svg" alt="Runtime ABI 200"></a>
  <a href="docs/installation.md"><img src="https://img.shields.io/badge/platform-Windows%20%7C%20Linux%20%7C%20macOS-blue.svg" alt="Platforms"></a>
  <a href="docs/index.md"><img src="https://img.shields.io/badge/docs-technical%20manual%20(EN%20%7C%20PT)-cyan.svg" alt="Documentation"></a>
</p>

> [!WARNING]
> **EXPERIMENTAL PRE-RELEASE (`1.8.0-dev`) — NOT READY FOR PRODUCTION USE**
>
> HP-HL `1.8.0-dev` is an **active development pre-release** on the road to v2.0. Language syntax, type rules, standard library APIs, compiler flags, and the runtime ABI (`200`) remain subject to **breaking changes without notice** between pre-release drops.
>
> **Do not deploy HP-HL `1.8.0-dev` in safety-critical, financial, security-sensitive, or production environments.** Review the [Operating Limitations & Stability Envelope](docs/index.md#operating-limitations--stability-envelope), [Known Issues](docs/known_issues.md), and [Compatibility Policy](COMPAT.md) before evaluating this release.

---

## Overview

**HP-HL** (*High Performance and High Level language*) is an Ahead-Of-Time (AOT) compiled systems programming language designed for game engines, real-time audio/graphics, high-throughput services, and performance-critical native software.

HP-HL compiles directly to native machine code via either a **direct x86-64 GAS backend** (fast compilation) or an **LLVM backend** (`-O0` to `-O3`, `-Os`/`-Oz`, `--lto`, `--release`, cross-compilation to AArch64 and WebAssembly). The standalone compiler binary is **`hphlc`**, which also ships an integrated Language Server Protocol (`hphlc --lsp`), Debug Adapter Protocol (`hphlc --dap`), and a self-hosted compiler (`selfhost/`) verified to a bit-for-bit 3-stage bootstrap fixed point.

- **English Technical Manual:** [docs/index.md](docs/index.md) · [Table of Contents](docs/SUMMARY.md)
- **Manual Técnico em Português (PT-BR):** [docs/pt/index.md](docs/pt/index.md)
- **Pre-Release Notes (`1.8.0-dev`):** [EN](docs/releases/RELEASE_NOTES_v1.8.0-dev.md) · [PT-BR](docs/pt/release_notes_1_8_0_dev.md)

---

## Language & Runtime Highlights (`1.8.0-dev`)

| Capability | Syntax / Technical Specification | Maturity |
| :--- | :--- | :--- |
| **Parametric & C Scalar Types** | `int<N>`, `uint<N>`, `float<N>`, contextual `i8..i64`, `u8..u64`, `f32`, `f64`, `byte`, `usize`, `isize`, `c_*` | Active |
| **Overflow Policies** | `int<32, wrap>`, `int<32, checked>`, `int<32, saturate>`, `int<32, promote>` | Active |
| **Memory Policies & Escape Analysis** | `stack`, `heap`, `arena`, `scratch`, `pool`, `shared`, `threadlocal`, `[[no_gc]]` / `@nogc`, interprocedural escape analysis | Active |
| **Generational GC (ABI `200`)** | 8B object header, `O(young + remembered)` Minor GC, cooperative STW safepoints, incremental Major GC, TLS roots, SSO strings | Experimental |
| **Unboxed Value Types** | Unboxed `Span<T>`, niche-optimized `Option<T>` / `Result<T, E>`, unboxed rich enums & tuples, zero-alloc stateless closures | Experimental |
| **C-Layout Structs, Unions & Bitfields** | Default C-layout `struct`, `union`, bitfields `: N`, `[[packed]]`, `[[alignas(N)]]`, `sizeof`/`alignof`/`offsetof` | Active |
| **Native C FFI & Bindgen** | `extern "lib" { ... }`, struct-by-value (`sret`), C varargs `...`, `[[cdecl]]`/`[[stdcall]]`/`[[win64]]`/`[[sysv64]]`, `callback_bind`, `libclang` bindgen | Active |
| **Type-Safe Enums v2** | Distinct enum types, `enum E : u8`, constant expressions, `E.FromInt`, `E.FromString`, methods on enums, `derive Equatable` / `Comparable` | Active |
| **Pattern Matching & Error Propagation** | Maranget exhaustiveness checking, `match` guards, `?` try operator on `Option<T>` / `Result<T, E>`, `defer` unwinding | Active |
| **Native Collections** | C-width `list<T>`, contiguous `list<PodStruct>`, `Span<T>`, SwissTable `set<T>` and typed `map<K, V>` | Experimental |
| **Native Concurrency & Real-Time** | `parallel { }`, `parallel foreach`, `spawn { }`, `channel<T>`, `atomic`, `lock`, lock-free Chase-Lev work-stealing, `now_ns()`, volatile MMIO, latency profiler | Experimental |
| **Metaprogramming & Attributes** | `const` / `comptime` CTFE, `static_assert`, `derive`, `reflect`, `[[inline]]`, `[[likely]]`, `[[noreturn]]`, `[[nodiscard]]` | Experimental |

---

## Compilation Pipeline

```text
Source Code (.hphl)
  │
  ├──► Lexer & Parser ──────────────────► AST
  │
  ├──► Semantic Analysis & Type System ─► Type-checked AST (invariance, @nogc, Maranget match, CTFE)
  │
  ├──► High-Level IR (HIR) ─────────────► Constant Folding, Inlining, Devirtualization, Escape Analysis
  │
  ├──► Mid-Level IR (MIR / SSA) ────────► Monomorphization & Memory Policies
  │
  ├──► Backend Selection:
  │      ├── x64 Native (GAS x86_64)  ──► Fast debug/iteration builds + --debug (DAP)
  │      ├── LLVM API (-O0..-O3/-Os/-Oz)► --release, --lto, --cpu, AArch64, WebAssembly (wasm32)
  │      └── IR Textual (--backend ir) ─► Inspectable .ll output
  │
  └──► Linker (libhphl_rt.a, --gc-sections, --strip) ──► Native Executable / Library / .wasm
```

---

## Building from Source (`1.8.0-dev` Pre-Release)

> [!NOTE]
> Pre-built binary installers are **not** bundled inside the Git repository for `1.8.0-dev`. Build `hphlc` directly from source or check the [Installation & Build Manual](docs/installation.md) ([PT-BR](docs/pt/installation.md)).

### Quick Start

Create `hello.hphl`:

```hphl
module app.hello;

void Main() {
    print("Hello, HP-HL 1.8.0-dev!\n");
}
```

Compile and run:

```bash
# Fast x64 native build and run
hphlc hello.hphl --run

# Optimized release build (LLVM -O3, dead-stripping, stripped symbols)
hphlc hello.hphl --release -o hello.exe
```

---

## Repository Structure

| Directory | Purpose |
| :--- | :--- |
| **`compiler/`** | Native C++ HP-HL compiler (`hphlc`): frontend, semantic analyzer, HIR/MIR, x64/LLVM backends, LSP/DAP, and C runtime (`compiler/src/runtime/`). |
| **`selfhost/`** | Self-hosted HP-HL compiler written in HP-HL (3-stage bootstrap fixed point `stage2.s == stage3.s`). |
| **`packages/`** | Official modular packages (`vulkan`, `window`, `imgui`, `skia`, `math3d`, `net`, `tensor`, `nn`, `rl`, `autograd`, `cv`, `llm`, etc.). |
| **`examples/`** | Language examples (`core`, `cookbook`, `parallel`, `gc`, `modules`, `showcase`) and full mini-projects under `examples/samples/` (`ai_race`, `cv_detector`, `llm_chat`, `llm_generator`). |
| **`docs/`** | Official aviation-grade Technical Manual in English (`docs/`) and Portuguese (`docs/pt/`), ADRs, and release notes (`docs/releases/`). |
| **`tests/`** | Positive, negative, stress, bindgen, native C-ABI (`tests/native_abi/`), and selfhost bootstrap/E2E test suites. |
| **`bench/`** | Microbenchmarks and definitive cross-language performance benchmarks (`bench/definitive/`). |
| **`tools/`** | Build scripts, test runner (`test.ps1`), doc validator (`check_docs.ps1`), backend parity checker, and `hphl-bindgen`. |
| **`editors/` & `ide/`** | VS Code / Cursor extension (`editors/vscode/`) and native **HP-HL IDE pre-release v0.2** (`ide/`). |
| **`web/`** | WebAssembly (`wasm32`) Snake demo and browser integration tests. |
| **`runtime/`** | Runtime ABI version manifest (`runtime/VERSION`, currently `200`). |

---

## Documentation Index (Flight Manual Structure)

| Section | English (`docs/`) | Português (`docs/pt/`) |
| :--- | :--- | :--- |
| **0. Operating Limitations & Status** | [Manual Index & Envelope](docs/index.md) · [v2 Backlog](docs/v2-status.md) · [Known Issues](docs/known_issues.md) · [Compatibility Policy](COMPAT.md) | [Índice & Envelope](docs/pt/index.md) · [Compatibilidade](docs/pt/compat.md) |
| **1. Architecture & CLI Toolchain** | [Compiler Architecture](docs/reference/architecture.md) · [CLI Reference (`hphlc`)](docs/reference/cli.md) | [Arquitetura do Compilador](docs/pt/reference_architecture.md) · [Referência CLI (`hphlc`)](docs/pt/reference_cli.md) |
| **2. Language Specification** | [Language Reference](docs/reference/language.md) | [Referência da Linguagem](docs/pt/reference_language.md) |
| **3. Memory Model, GC & Concurrency** | [Memory & GC Reference](docs/reference/memory.md) · [Performance Guide](docs/performance_guide.md) | [Memória & GC](docs/pt/reference_memory.md) · [Guia de Performance](docs/pt/performance_guide.md) |
| **4. Native ABI, Layout & FFI** | [Native ABI & Layout Spec](docs/reference/abi.md) · [FFI & C Interop](docs/reference/ffi.md) | [ABI Nativa & Layout](docs/pt/reference_abi.md) · [FFI & Interop C](docs/pt/reference_ffi.md) |
| **5. Stdlib & Runtime Primitives** | [Standard Library](docs/stdlib/index.md) · [Runtime Primitives](docs/stdlib/runtime.md) | [Biblioteca Padrão](docs/pt/stdlib_index.md) · [Primitivas do Runtime](docs/pt/stdlib_runtime.md) |
| **6. Procedures & Diagnostics** | [Installation](docs/installation.md) · [Packages](docs/PACKAGES.md) · [Diagnostics](docs/reference/diagnostics.md) · [Crash Containment](docs/CRASH_CONTAINMENT.md) · [Migration](docs/migration.md) | [Instalação](docs/pt/installation.md) · [Pacotes](docs/pt/packages.md) · [Diagnósticos](docs/pt/reference_diagnostics.md) · [Migração](docs/pt/migration.md) |
| **7. Tutorials & Domain Guides** | [30-Min Tutorial](docs/tutorial/30min.md) · [Cookbook](docs/cookbook/index.md) · [Vulkan Engines](docs/vulkan_game_engines.md) · [WebAssembly](docs/webassembly.md) | [Tutorial 30 Min](docs/pt/tutorial_30min.md) · [Cookbook](docs/pt/cookbook_index.md) · [Vulkan Engines](docs/pt/vulkan_game_engines.md) · [WebAssembly](docs/pt/webassembly.md) |
| **Releases** | [v1.8.0-dev Pre-Release Notes](docs/releases/RELEASE_NOTES_v1.8.0-dev.md) · [v1.0.0 Archive](docs/releases/RELEASE_NOTES_v1.0.0.md) · [Changelog](CHANGELOG.md) | [Notas v1.8.0-dev](docs/pt/release_notes_1_8_0_dev.md) |

---

## License

HP-HL is open source under the MIT License. See [LICENSE](LICENSE) and [NOTICE](NOTICE) for details.
