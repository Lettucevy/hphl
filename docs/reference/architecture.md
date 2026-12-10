# Compiler Architecture, Backends & Self-Hosting (`1.8.0-dev`)

**Document ID:** `HPHL-REF-ARCH-1.8`  
**Applicable Version:** `1.8.0-dev` (Pre-Release) · Runtime ABI `200`

> [!WARNING]
> **EXPERIMENTAL PRE-RELEASE (`1.8.0-dev`):** Internal IR representations (HIR/MIR), backend codegen details, and optimization passes are actively evolving toward `2.0.0`. Do not depend on `--dump-hir` or `--dump-mir` textual formats for external tooling stability.

---

## 1. End-to-End Compilation Pipeline

`hphlc` is an Ahead-Of-Time (AOT) native compiler organized into six deterministic stages:

```mermaid
flowchart TD
    SRC["Source (.hphl) + Imports / Packages"] --> LEX["1. Lexer & Parser (frontend/)"]
    LEX --> AST["Typed AST (ast/)"]
    AST --> SEM["2. Semantic Analyzer (semantic/)<br/>Types, Invariance, @nogc, CTFE, Maranget Match"]
    SEM --> HIR["3. HIR Lowering & Opt (hir/)<br/>Inlining, Devirtualization, Escape Analysis"]
    HIR --> MIR["4. MIR / SSA (mir/)<br/>Monomorphization & Memory Policies"]
    MIR --> BE{"5. Backend Selection"}
    BE -->|"--backend x64 (default)"| X64["Native x86-64 GAS (codegen/)<br/>Fast compile + DAP --debug"]
    BE -->|"--backend llvm / --release"| LLVM["LLVM C++ API (irgen/ + llvmapi.cpp)<br/>-O0..-O3, -Os/-Oz, --lto, AArch64, WASM"]
    BE -->|"--backend ir"| IR["Textual LLVM IR (.ll)<br/>No linking"]
    X64 --> LINK["6. Linker + Modular libhphl_rt.a<br/>(--gc-sections, --strip, --split-debug)"]
    LLVM --> LINK
    LINK --> OUT["Native Executable / Shared Lib / .wasm"]
```

### Stage-by-Stage Responsibilities

| Stage | Primary Source Directory | Key Guarantees & Passes |
| :--- | :--- | :--- |
| **1. Frontend (Lex/Parse)** | `compiler/src/frontend/` | UTF-8 tokenization, recursive-descent + Pratt expression parsing, `[[...]]` attributes, `extern "lib" { ... }` blocks, contextual scalar aliases (`i8..i64`, `f32`, `f64`, `c_*`). |
| **2. Module & Package Loader** | `compiler/src/loader/` | Resolves `module`, `import`, `import ... as ...`, `-I` search paths, `.hpproj` manifests, `package.hpkg` dependencies, and hash-based incremental caching (`driver/incremental.cpp`). |
| **3. Semantic Analysis** | `compiler/src/semantic/` | Type checking, C-default struct layout (`sizeof`/`alignof`/`offsetof`), enum v2 typing, Maranget match exhaustiveness, container invariance, strict integer narrowing, `@nogc`/`[[no_gc]]` call-graph enforcement, recursive FFI validation, `const`/`comptime` CTFE evaluator (with fuel limit), sound return/uninit/null dataflow. |
| **4. HIR & HIR Optimizer** | `compiler/src/hir/` | Lowers AST to High-Level IR; performs constant folding, dead code elimination, HIR function inlining, class devirtualization, unboxed `Span`/`Option`/`Result`/rich-enum/tuple lowering, shadow-stack elision, and interprocedural escape analysis (static non-escape for `arena`/`scratch`/`Span`). |
| **5. MIR & SSA** | `compiler/src/mir/` | Three-address CFG basic blocks (`--dump-mir`), optional SSA construction (`--ssa`), monomorphization and memory policy lowering. |
| **6. Code Generation** | `compiler/src/codegen/` (x64) · `compiler/src/irgen/` + `llvmapi.cpp` (LLVM) | Direct x86-64 GAS assembly emission (`x64`) or LLVM IR / native object emission (`llvm`) with TBAA metadata, `internal` linkage, inline bounds checks, and interprocedural parameter attribute deduction. |
| **7. Runtime & Linking** | `compiler/src/runtime/` | Modular static archive `libhphl_rt.a` (split into `core`, `alloc`, `gc`, `collections`, `concurrency`, `strings`, `mem`, `net`, `img`, `debug`, `rt`) enabling linker `--gc-sections` dead-stripping. |

---

## 2. Backend Parity & Target Matrix

> [!IMPORTANT]
> **Parity Rule:** Every language feature added in v2 must pass regression tests on **both** `x64` and `llvm` backends (verified by `tools/check_backend_parity.ps1`). Differences listed below are intentional architectural boundaries, not accidental divergence.

| Capability | `x64` (Native GAS) | `llvm` (LLVM API) | `aarch64` (`--target`) | `wasm32` (`--target`) |
| :--- | :---: | :---: | :---: | :---: |
| **Compilation Speed** | Fastest (no LLVM overhead) | Moderate (`-O0`) to Slower (`-O3`/`--lto`) | Via LLVM | Via LLVM |
| **Optimization Levels** | Peephole + local regalloc | `-O0`, `-O1`, `-O2`, `-O3`, `-Os`, `-Oz` | `-O0`..`-O3`, `-Os`, `-Oz` | `-O0`..`-O3`, `-Os`, `-Oz` |
| **`--release` Mode** | Switches to LLVM `-O3` | Full (`-O3`, `--gc-sections`, `--strip`) | Supported | Supported |
| **Link-Time Optimization (`--lto`)** | Not applicable | Supported (merges runtime `.bc`, `-O1+`, native host) | Not supported | Not supported |
| **DAP Interactive Debugging (`--debug`)** | Supported (primary debug backend) | Limited (DWARF via LLVM) | Limited | Browser DevTools |
| **C-ABI Struct by Value (`sret`)** | Supported (Win64 / SysV) | Supported | Supported | Linear memory ABI |
| **C Varargs (`...`) & Calling Convs** | Supported (`win64`/`sysv64`) | Supported (`ccc`/`stdcall`/`fastcall`/`win64`/`sysv64`) | Target fallback | Target fallback |
| **Generational GC (ABI `200`)** | Supported | Supported | Supported | Supported (single-threaded) |
| **Native Threads / `spawn` / `parallel`** | Supported (Win32 / POSIX) | Supported (Win32 / POSIX) | Supported | **Not supported** (single-threaded) |
| **SIMD (`float<32, N>`)** | Basic | Full LLVM vectorization | Full LLVM NEON | WASM SIMD128 (experimental) |

---

## 3. Integrated Tooling Subsystems

| Subsystem | Source Location | Invocation | Description |
| :--- | :--- | :--- | :--- |
| **LSP Server** | `compiler/src/lsp/` | `hphlc --lsp` | JSON-RPC over stdio: live diagnostics, hover types, go-to-definition, completion, semantic tokens. |
| **DAP Server** | `compiler/src/dap/` | `hphlc --dap` | Debug Adapter Protocol over stdio: breakpoints, stepping, stack frames, enum variant-name formatting. |
| **Incremental Driver** | `compiler/src/driver/` | `hphlc --incremental` | Content-hash cache avoiding redundant recompilation of unchanged modules. |
| **C Bindgen** | `tools/hphl-bindgen/` | `python tools/hphl-bindgen/hphl_bindgen.py` | `libclang` AST-based C header translator generating `extern`, structs, unions, bitfields, and `static_assert` layout checks. |
| **Crash Containment** | `compiler/src/runtime/debug/` | Automatic on unhandled fault | Captures OS signal/SEH exception, registers, stack trace, and `RuntimeTag` into `crash.log`. |

---

## 4. Self-Hosted Compiler (`selfhost/`)

HP-HL maintains a self-hosted compiler written in HP-HL under `selfhost/src/`.

### 3-Stage Bootstrap Convergence Gate

The self-host verification pipeline (`tests/scripts/test_bootstrap.ps1` and `tests/scripts/test_selfhost_e2e.ps1`) enforces:

1. **Stage 1 (`sh1`):** `hphlc` (C++) compiles `selfhost/src/` → `sh1`.
2. **Stage 2 (`sh2`):** `sh1` compiles `selfhost/src/` → `stage2.s` + `sh2`.
3. **Stage 3 (`sh3`):** `sh2` compiles `selfhost/src/` → `stage3.s`.
4. **Fixed-Point Assertion:** `stage2.s` and `stage3.s` must be **bit-for-bit identical**.

### Verified Parity (`1.8.0-dev`)

- **E2E Corpus:** 45 targets (35 positive + 10 negative) verified byte-identical against `hphlc` on the self-compiled `sh2` binary.
- **v2 Feature Coverage:** Full enum v2 typing, module visibility (`internal`, top-level `private`/`protected` rejection), ABI `200` runtime check, `[[...]]` attributes, enum methods, struct operators/literals, `set<T>` + `map<K, V>`, `const`/`comptime`/`static_assert`, `defer`, container invariance, and match exhaustiveness.
- **Known Scope Boundary:** `selfhost/` emits native x86-64 GAS assembly only; LLVM IR emission, `--lsp`, and `--dap` remain exclusive to the C++ `hphlc` driver.
