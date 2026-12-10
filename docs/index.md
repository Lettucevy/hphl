# HP-HL Technical Manual (`1.8.0-dev` Pre-Release)

**Document ID:** `HPHL-AFM-INDEX-1.8`  
**Compiler Version:** `1.8.0-dev` ([`compiler/src/version.h`](../compiler/src/version.h))  
**Runtime ABI Version:** `200` ([`runtime/VERSION`](../runtime/VERSION))  
**Language Switch:** **English** · [Português (PT-BR)](pt/index.md)

> [!WARNING]
> **OPERATING LIMITATION — EXPERIMENTAL PRE-RELEASE (`1.8.0-dev`) — NOT FOR PRODUCTION USE**
>
> HP-HL `1.8.0-dev` is an **active development pre-release** on the road to `2.0.0`.
> - **Source stability:** Syntax, standard library APIs, and compiler flags are **not frozen** and may break between pre-release drops.
> - **Binary stability:** Runtime ABI `200` (8-byte GC header) is incompatible with `1.0.0` (`ABI 100`) and may still change before `2.0.0`.
> - **Prohibited use:** Do **not** deploy `1.8.0-dev` in production, safety-critical, financial, or security-critical workloads.
> - **Release notes:** Read [`releases/RELEASE_NOTES_v1.8.0-dev.md`](releases/RELEASE_NOTES_v1.8.0-dev.md) and [`known_issues.md`](known_issues.md) before use.

---

## Operating Limitations & Stability Envelope

### Stability Matrix by Subsystem

| Subsystem | Status (`1.8.0-dev`) | Verified Backends | Operational Notes / Red-Line Limits |
| :--- | :---: | :---: | :--- |
| **Core Language & Types (v2)** | **Active** | `x64`, `llvm`, `selfhost` | Distinct enums, `?` try operator, Maranget `match`, invariance, strict narrowing, `defer`, `const`/`comptime`. |
| **C-Layout Structs, Unions, Bitfields & FFI** | **Active** | `x64`, `llvm` | Verified against GCC C ABI (`ABI-010`). GC refs and rich enums are strictly forbidden in `extern`. |
| **Generational GC & Runtime ABI `200`** | **Experimental** | `x64`, `llvm`, `aarch64`, `wasm32` | 8B header, TLS roots, incremental Major GC. ABI `200` is not frozen until `2.0.0`. |
| **Unboxed Value Types & Escape Analysis** | **Experimental** | `x64`, `llvm` | Unboxed `Span<T>`, `Option<T>`, `Result<T, E>`, rich enums, tuples, static non-escape for `arena`/`scratch`. |
| **Native Collections (`list`, `set`, `map`)** | **Experimental** | `x64`, `llvm` | C-width `list<T>`, contiguous `list<PodStruct>`, SwissTable `set<T>` / `map<K, V>`. |
| **Concurrency (`spawn`, `parallel`, `channel`)** | **Experimental** | `x64`, `llvm`, `aarch64` | **Not supported on `wasm32`** (single-threaded target). |
| **Real-Time (`@nogc`, MMIO, Latency Profiler)** | **Experimental** | `x64`, `llvm` | `@nogc`/`[[no_gc]]` enforced statically on call graph; `now_ns()` monotonic clock; volatile MMIO. |
| **LLVM `--release` & `--lto`** | **Active** | `llvm` (host) | `--lto` requires `-O1+` and native host target; `--cpu native` is non-portable across CPUs. |
| **Self-Hosted Compiler (`selfhost/`)** | **Active** | `x64` only | Bit-for-bit 3-stage bootstrap fixed point (`stage2.s == stage3.s`), 45-target E2E parity. |
| **LSP (`--lsp`) & DAP (`--dap`)** | **Experimental** | `hphlc` driver | DAP primary backend is `x64 --debug`. |

---

## Manual Sections (Flight Manual Structure)

### Section 0 — Operating Limitations, Status & Releases
| Document | Purpose |
| :--- | :--- |
| [v1.8.0-dev Pre-Release Notes](releases/RELEASE_NOTES_v1.8.0-dev.md) | Executive summary, breaking changes from `1.0.0`, verification gates. |
| [v2 Living Backlog & Status](v2-status.md) | Completed v2 items, open release gates (`SH-003`), and open scope decisions. |
| [Known Issues & Workarounds](known_issues.md) | Confirmed issues, fixes, workarounds, and bug-reporting checklist. |
| [Compatibility Policy](../COMPAT.md) | Breaking-change policy, enum v2 rules, and deprecation contract. |
| [Versioning & ABI Policy](COMPAT.md) | Semantic versioning rules and Runtime ABI `200` compatibility contract. |

### Section 1 — System Architecture & CLI Toolchain
| Document | Purpose |
| :--- | :--- |
| [Compiler Architecture, Backends & Self-Hosting](reference/architecture.md) | 6-stage pipeline, HIR/MIR, backend parity matrix, and 3-stage bootstrap. |
| [CLI Reference Manual (`hphlc`)](reference/cli.md) | Exhaustive flag reference, optimization profiles, cross-targets, exit codes. |

### Section 2 — Language Specification
| Document | Purpose |
| :--- | :--- |
| [Complete Language Reference](reference/language.md) | Lexical structure, parametric & contextual types, enums v2, classes/structs, generics, `match`, `comptime`, attributes. |

### Section 3 — Memory Model, GC & Concurrency
| Document | Purpose |
| :--- | :--- |
| [Memory Model & Generational GC](reference/memory.md) | Allocation policies (`stack`, `heap`, `arena`, `scratch`, `pool`, `shared`), `@nogc`, escape analysis, ABI `200` GC. |
| [Performance Guide](performance_guide.md) | Structs vs classes, cache locality, SoA, unboxed patterns, zero-alloc hot paths. |

### Section 4 — Native ABI, Data Layout & FFI
| Document | Purpose |
| :--- | :--- |
| [Native ABI, Data Layout & Binary Guarantees](reference/abi.md) | Exact scalar sizes, C-default struct layout, `union`, bitfields, `sret`, varargs `...`, calling conventions, FFI prohibitions. |
| [FFI v2 & C Interoperability](reference/ffi.md) | `extern "lib" { ... }`, `hphl-bindgen` (`libclang`), `callback_bind`, raw pointers, volatile MMIO. |

### Section 5 — Standard Library & Runtime Primitives
| Document | Purpose |
| :--- | :--- |
| [Standard Library (`stdlib`)](stdlib/index.md) | Built-in modules, math, strings, I/O, collections, networking. |
| [Runtime Primitives](stdlib/runtime.md) | Low-level runtime builtins (`gc_*`, `mem_*`, `thread_*`, `now_ns`, `latency_*`, `str_is_sso`). |

### Section 6 — Normal & Abnormal Procedures
| Document | Purpose |
| :--- | :--- |
| [Build & Installation Manual](installation.md) | Building `hphlc` from source on Windows, Linux, and macOS. |
| [Package Management & Modules](PACKAGES.md) | `.hpproj`, `package.hpkg`, `hphl.lock`, `fetch`/`install`/`publish`. |
| [Diagnostics & Error Codes](reference/diagnostics.md) | Compiler error catalog (`E####`) and recovery guidance. |
| [Crash Containment (`crash.log`)](CRASH_CONTAINMENT.md) | Abnormal procedure: interpreting `crash.log`, `RuntimeTag`, fault addresses, and stack traces. |
| [Migration Guide](migration.md) | Mechanical migration from `1.0.0` to `1.8.0-dev` / v2. |

### Section 7 — Tutorials, Cookbooks & Domain Guides
| Document | Purpose |
| :--- | :--- |
| [HP-HL in 30 Minutes](tutorial/30min.md) | Guided hands-on introduction to HP-HL syntax, memory, and concurrency. |
| [Design Patterns Cookbook](cookbook/index.md) | Idiomatic patterns using `Option`, `Result`, `?`, `defer`, arenas, and channels. |
| [Game Engine Architecture with Vulkan](vulkan_game_engines.md) | Real-time rendering loops, C-layout Vulkan structs, and frame arenas. |
| [WebAssembly & Browser Integration](webassembly.md) | Compiling to `wasm32-unknown-unknown`, JS interop, and Canvas rendering. |
