# CLI Reference Manual (`hphlc` — `1.8.0-dev`)

**Document ID:** `HPHL-REF-CLI-1.8`  
**Applicable Version:** `1.8.0-dev` (Pre-Release) · Source of Truth: [`compiler/src/main.cpp`](../../compiler/src/main.cpp)

> [!WARNING]
> **EXPERIMENTAL PRE-RELEASE (`1.8.0-dev`):** CLI flags and default profiles may evolve before `2.0.0`. Always verify active flags in your binary with `hphlc --help` and `hphlc --version`.

---

## 1. Command Synopsis

```text
hphlc <file.hphl> [options]
hphlc --project <file.hpproj> [options]
hphlc --package <dir> [options]
hphlc <fetch|install|publish> [args]
hphlc --lsp | --dap
hphlc -v | --version | -h | --help
```

---

## 2. Complete Flag Specification

### 2.1 Output & Execution Control

| Flag | Arguments | Default | Behavior & Constraints |
| :--- | :--- | :--- | :--- |
| `-o <path>` | File path | `<input>.exe` (Win) / `<input>` (POSIX) | Sets the output executable, object, or assembly path. |
| `--run` | — | Off | Compiles, links, and immediately executes the resulting binary, forwarding its exit code. Incompatible with `--no-link` and `--backend ir`. |
| `--no-link` | — | Off | Stops after assembly (`.s`) or object (`.o`) generation without invoking the system linker. |
| `--keep-asm` | — | Off | Preserves the intermediate `.s` (x64) or `.ll` (LLVM) file alongside the output. |
| `--shared` | — | Off | Links the output as a shared/dynamic library (`.dll` / `.so` / `.dylib`). |

### 2.2 Backend, Optimization & Binary Packaging

| Flag | Arguments | Default | Behavior & Constraints |
| :--- | :--- | :--- | :--- |
| `--backend <name>` | `x64` \| `llvm` \| `ir` | `x64` | `x64`: direct x86-64 GAS codegen. `llvm`: LLVM C++ API native codegen. `ir`: emits textual `.ll` only (no executable). |
| `-O0`, `-O1`, `-O2`, `-O3` | — | `-O0` | LLVM optimization pipeline level. Ignored by `x64` backend unless `--backend llvm` is active. |
| `-Os`, `-Oz` | — | Off | LLVM binary-size optimization (`-Os`: balanced size; `-Oz`: aggressive minimum size). |
| `--release` | — | Off | Composite release profile: activates `--backend llvm`, `-O3`, linker dead-stripping (`--gc-sections`), symbol stripping (`--strip`), and omits crash-dump debug bloat. |
| `--strip` | — | Off | Strips symbol and debug tables from the linked binary (`-s`). |
| `--split-debug` | — | Off | Extracts debug info into `<output>.debug` via `objcopy` and strips the main binary. |
| `--cpu <arch>` | `x86-64`, `x86-64-v2`, `x86-64-v3`, `native`, … | `x86-64-v2` | Target CPU microarchitecture for instruction selection (SSE4.2/POPCNT at `v2`; AVX2/FMA at `v3`; host CPU with `native`). |
| `--lto` | — | Off | Link-Time Optimization: merges runtime LLVM bitcode (`runtime.bc`) into the user module for cross-boundary inlining. Requires `--backend llvm`, `-O1` or higher, and native host target. |

> [!CAUTION]
> **CPU Portability Warning:** Passing `--cpu native` or `--cpu x86-64-v3` emits AVX2/BMI instructions that will trigger `SIGILL` / `STATUS_ILLEGAL_INSTRUCTION` on older CPUs. Use the default `x86-64-v2` for distributable x86-64 builds.

### 2.3 Cross-Compilation Targets

| Flag | Arguments | Default | Behavior & Constraints |
| :--- | :--- | :--- | :--- |
| `--target <triple>` | Target triple | Host triple | Enables cross-compilation via LLVM. Supported triples include `wasm32-unknown-unknown`, `aarch64-linux-gnu`, `aarch64-pc-windows-msvc`, `x86_64-unknown-linux-gnu`, `x86_64-pc-windows-gnu`. |
| `--target-os <os>` | `windows` \| `linux` \| `macos` | Host OS | Overrides conditional compilation OS target predicate. |

### 2.4 Debugging, Diagnostics & IR Inspection

| Flag | Arguments | Default | Behavior & Constraints |
| :--- | :--- | :--- | :--- |
| `--debug` | — | Off | Emits debug instrumentation and line tables (primary mode for DAP debugging on `x64`). |
| `--null-checks` | — | Off | Inserts explicit null-dereference guards emitting descriptive panics instead of OS access violations / segfaults. |
| `--dump-hir` | — | Off | Prints the lowered High-Level IR to stdout and exits (`0`). |
| `--dump-mir` | — | Off | Prints the Mid-Level IR (basic blocks + three-address code) to stdout and exits (`0`). |
| `--ssa` | — | Off | Used with `--dump-mir`: constructs and prints SSA form (phi nodes). |
| `--language <lang>` | `en` \| `ptbr` \| `es` | `en` | Selects the locale for compiler diagnostic messages and error descriptions. |

### 2.5 Projects, Incremental Builds & Packages

| Flag / Subcommand | Arguments | Default | Behavior & Constraints |
| :--- | :--- | :--- | :--- |
| `--project <file.hpproj>` | Manifest path | — | Builds a multi-file/multi-task project defined by a `.hpproj` manifest. |
| `--task <name>` | Task name | All tasks | Compiles only the named build task inside the `.hpproj` manifest. |
| `-I <dir>` | Directory path | — | Adds a module import search directory (repeatable). |
| `-f`, `--force`, `--rebuild` | — | Off | Ignores timestamp/hash freshness checks and forces full recompilation. |
| `--incremental` | — | Off | Enables content-hash incremental compilation cache. |
| `--jobs <N>` | Integer `>= 0` | `0` (auto) | Limits parallel compilation workers (`0` = hardware thread count). |
| `--package <dir>` | Directory | — | Builds a package directory containing `package.hpkg`. |
| `--frozen-lockfile` | — | Off | Fails build if `hphl.lock` does not match `package.hpkg` (CI reproducibility). |
| `fetch <name@ver>` | Package spec | — | Fetches a package version into the local cache. |
| `install` | — | — | Resolves and installs dependencies from `package.hpkg` in the current directory. |
| `publish [dir] [--out <reg>]` | Dir & registry | `.` | Packages and publishes a module into a local/target registry directory. |

### 2.6 IDE Protocol Servers & Info

| Flag | Behavior |
| :--- | :--- |
| `--lsp` | Starts the Language Server Protocol server over `stdin`/`stdout`. |
| `--dap` | Starts the Debug Adapter Protocol server over `stdin`/`stdout`. |
| `-v`, `--version` | Prints `hphlc` version string (`1.8.0-dev`) and exits `0`. |
| `-h`, `--help` | Prints concise CLI usage summary and exits `0`. |

---

## 3. Exit Codes

| Exit Code | Meaning | Action |
| :---: | :--- | :--- |
| **`0`** | Success (compilation, IR dump, `--version`, `--help`, or `--run` program returned `0`). | Proceed. |
| **`1`** | Compilation error (syntax, semantic, type, FFI, `@nogc`, or missing file) or linker failure. | Inspect stderr diagnostic code (`E####`) and [`diagnostics.md`](diagnostics.md). |
| **`N != 0`** | Under `--run`, mirrors the child program's non-zero exit status or crash signal. | Inspect program output or `crash.log` ([`CRASH_CONTAINMENT.md`](../CRASH_CONTAINMENT.md)). |

---

## 4. Standard Operational Profiles

```bash
# 1. Fast local edit-compile-run loop (x64 native)
hphlc app.hphl --run

# 2. Defensive debug build with null-check panics and DAP symbols
hphlc app.hphl --debug --null-checks -o app_dbg.exe

# 3. Maximum performance release build (LLVM -O3 + dead-strip + strip)
hphlc app.hphl --release -o app.exe

# 4. Maximum performance with runtime LTO and host CPU instructions
hphlc app.hphl --backend llvm -O3 --lto --cpu native --strip -o app_fast.exe

# 5. Smallest binary size with separated debug symbols
hphlc app.hphl --backend llvm -Oz --split-debug -o app_min.exe

# 6. WebAssembly module compilation
hphlc web/snake.hphl --backend llvm -O2 --target wasm32-unknown-unknown -o web/snake.wasm

# 7. Inspect generated LLVM IR without linking
hphlc app.hphl --backend ir -O2 --keep-asm
```
