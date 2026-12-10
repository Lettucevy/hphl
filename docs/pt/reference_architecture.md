# Arquitetura do Compilador, Backends & Self-Hosting (`1.8.0-dev`)

**ID do Documento:** `HPHL-REF-ARCH-1.8-PT`  
**Versão Aplicável:** `1.8.0-dev` (Pre-Release) · ABI do Runtime `200`

> [!WARNING]
> **PRÉ-LANÇAMENTO EXPERIMENTAL (`1.8.0-dev`):** Representações internas de IR (HIR/MIR), detalhes de geração de código e passes de otimização estão em evolução ativa rumo à `2.0.0`. Não dependa do formato textual de `--dump-hir` ou `--dump-mir` para ferramentas externas.

---

## 1. Pipeline Completo de Compilação

O `hphlc` é um compilador nativo Ahead-Of-Time (AOT) organizado em seis estágios determinísticos:

```mermaid
flowchart TD
    SRC["Código-Fonte (.hphl) + Imports / Pacotes"] --> LEX["1. Lexer & Parser (frontend/)"]
    LEX --> AST["AST Tipada (ast/)"]
    AST --> SEM["2. Análise Semântica (semantic/)<br/>Tipos, Invariância, @nogc, CTFE, Match Maranget"]
    SEM --> HIR["3. HIR & Otimizador HIR (hir/)<br/>Inlining, Devirtualização, Análise de Escape"]
    HIR --> MIR["4. MIR / SSA (mir/)<br/>Monomorfização & Políticas de Memória"]
    MIR --> BE{"5. Seleção de Backend"}
    BE -->|"--backend x64 (padrão)"| X64["x86-64 GAS Nativo (codegen/)<br/>Compilação rápida + DAP --debug"]
    BE -->|"--backend llvm / --release"| LLVM["LLVM C++ API (irgen/ + llvmapi.cpp)<br/>-O0..-O3, -Os/-Oz, --lto, AArch64, WASM"]
    BE -->|"--backend ir"| IR["LLVM IR Textual (.ll)<br/>Sem linkagem"]
    X64 --> LINK["6. Linker + libhphl_rt.a Modular<br/>(--gc-sections, --strip, --split-debug)"]
    LLVM --> LINK
    LINK --> OUT["Executável Nativo / Biblioteca / .wasm"]
```

### Responsabilidades por Estágio

| Estágio | Diretório Principal | Garantias e Passes Executados |
| :--- | :--- | :--- |
| **1. Frontend (Lex/Parse)** | `compiler/src/frontend/` | Tokenização UTF-8, parser recursivo descendente + Pratt para expressões, atributos `[[...]]`, blocos `extern "lib" { ... }`, aliases escalares contextuais (`i8..i64`, `f32`, `f64`, `c_*`). |
| **2. Loader de Módulos & Pacotes** | `compiler/src/loader/` | Resolve `module`, `import`, `import ... as ...`, diretórios `-I`, manifestos `.hpproj`, dependências `package.hpkg` e cache incremental baseado em hash (`driver/incremental.cpp`). |
| **3. Análise Semântica** | `compiler/src/semantic/` | Verificação de tipos, layout C padrão em `struct` (`sizeof`/`alignof`/`offsetof`), tipagem de enum v2, exaustividade de `match` (Maranget), invariância de coleções, rejeição estrita de narrowing inteiro, verificação de call-graph `@nogc`/`[[no_gc]]`, validação FFI recursiva, avaliador CTFE `const`/`comptime` (com limite de combustível), dataflow sólido de retorno/não-inicialização/nulos. |
| **4. HIR & Otimizador HIR** | `compiler/src/hir/` | Rebaixa AST para High-Level IR; executa constant folding, eliminação de código morto, inlining em HIR, devirtualização de classes, representação unboxed de `Span`/`Option`/`Result`/enums ricos/tuplas, elisão de shadow-stack e análise de escape interprocedimental (não-escape estático para `arena`/`scratch`/`Span`). |
| **5. MIR & SSA** | `compiler/src/mir/` | Blocos básicos CFG em código de três endereços (`--dump-mir`), construção opcional de forma SSA (`--ssa`), monomorfização e políticas de memória. |
| **6. Geração de Código** | `compiler/src/codegen/` (x64) · `compiler/src/irgen/` + `llvmapi.cpp` (LLVM) | Emissão direta de assembly GAS x86-64 (`x64`) ou LLVM IR / código objeto nativo (`llvm`) com metadados TBAA, linkage `internal`, bounds checks inline e dedução interprocedimental de atributos de parâmetros. |
| **7. Runtime & Linkagem** | `compiler/src/runtime/` | Biblioteca estática modular `libhphl_rt.a` (dividida em `core`, `alloc`, `gc`, `collections`, `concurrency`, `strings`, `mem`, `net`, `img`, `debug`, `rt`) permitindo remoção de código morto via `--gc-sections`. |

---

## 2. Matriz de Paridade de Backends e Alvos

> [!IMPORTANT]
> **Regra de Paridade:** Todo recurso de linguagem da v2 deve passar na suíte de regressão em **ambos** os backends `x64` e `llvm` (verificado por `tools/check_backend_parity.ps1`). As diferenças abaixo são limites arquiteturais intencionais.

| Capacidade | `x64` (GAS Nativo) | `llvm` (LLVM API) | `aarch64` (`--target`) | `wasm32` (`--target`) |
| :--- | :---: | :---: | :---: | :---: |
| **Velocidade de Compilação** | Mais rápida (sem overhead LLVM) | Moderada (`-O0`) a Mais lenta (`-O3`/`--lto`) | Via LLVM | Via LLVM |
| **Níveis de Otimização** | Peephole + regalloc local | `-O0`, `-O1`, `-O2`, `-O3`, `-Os`, `-Oz` | `-O0`..`-O3`, `-Os`, `-Oz` | `-O0`..`-O3`, `-Os`, `-Oz` |
| **Modo `--release`** | Aciona LLVM `-O3` | Completo (`-O3`, `--gc-sections`, `--strip`) | Suportado | Suportado |
| **Link-Time Optimization (`--lto`)** | Não aplicável | Suportado (funde `runtime.bc`, `-O1+`, host nativo) | Não suportado | Não suportado |
| **Depuração Interativa DAP (`--debug`)** | Suportado (backend primário de debug) | Limitado (DWARF via LLVM) | Limitado | DevTools do Navegador |
| **Struct por Valor C-ABI (`sret`)** | Suportado (Win64 / SysV) | Suportado | Suportado | ABI de memória linear |
| **Varargs C (`...`) & Calling Convs** | Suportado (`win64`/`sysv64`) | Suportado (`ccc`/`stdcall`/`fastcall`/`win64`/`sysv64`) | Fallback por alvo | Fallback por alvo |
| **GC Geracional (ABI `200`)** | Suportado | Suportado | Suportado | Suportado (single-thread) |
| **Threads Nativas / `spawn` / `parallel`** | Suportado (Win32 / POSIX) | Suportado (Win32 / POSIX) | Suportado | **Não suportado** (single-thread) |
| **SIMD (`float<32, N>`)** | Básico | Vetorização completa LLVM | LLVM NEON completo | WASM SIMD128 (experimental) |

---

## 3. Subsistemas de Ferramentas Integrados

| Subsistema | Localização | Invocação | Descrição |
| :--- | :--- | :--- | :--- |
| **Servidor LSP** | `compiler/src/lsp/` | `hphlc --lsp` | JSON-RPC sobre stdio: diagnósticos em tempo real, hover de tipos, go-to-definition, autocomplete e tokens semânticos. |
| **Servidor DAP** | `compiler/src/dap/` | `hphlc --dap` | Debug Adapter Protocol sobre stdio: breakpoints, stepping, stack frames e exibição de enums pelo nome da variante. |
| **Driver Incremental** | `compiler/src/driver/` | `hphlc --incremental` | Cache baseado em hash de conteúdo evitando recompilação de módulos inalterados. |
| **C Bindgen** | `tools/hphl-bindgen/` | `python tools/hphl-bindgen/hphl_bindgen.py` | Tradutor de headers C baseado na AST do `libclang`, gerando `extern`, structs, unions, bitfields e `static_assert` de layout. |
| **Contenção de Falhas** | `compiler/src/runtime/debug/` | Automático em falha fatal | Captura sinais do SO / exceções SEH, registradores, stack trace e `RuntimeTag` em `crash.log`. |

---

## 4. Compilador Self-Hosted (`selfhost/`)

O HP-HL mantém um compilador self-hosted escrito na própria linguagem em `selfhost/src/`.

### Gate de Convergência de Bootstrap em 3 Estágios

A pipeline de verificação (`tests/scripts/test_bootstrap.ps1` e `tests/scripts/test_selfhost_e2e.ps1`) exige:

1. **Estágio 1 (`sh1`):** `hphlc` (C++) compila `selfhost/src/` → `sh1`.
2. **Estágio 2 (`sh2`):** `sh1` compila `selfhost/src/` → `stage2.s` + `sh2`.
3. **Estágio 3 (`sh3`):** `sh2` compila `selfhost/src/` → `stage3.s`.
4. **Asserção de Ponto Fixo:** `stage2.s` e `stage3.s` devem ser **idênticos bit a bit**.

### Paridade Verificada (`1.8.0-dev`)

- **Corpus E2E:** 45 alvos (35 positivos + 10 negativos) verificados byte-a-byte contra o `hphlc` usando o binário `sh2` autocompilado.
- **Cobertura v2:** Tipagem completa de enum v2, visibilidade de módulo (`internal`, rejeição de `private`/`protected` no topo), verificação de ABI `200`, atributos `[[...]]`, métodos em enum, operadores/literais de struct, `set<T>` + `map<K, V>`, `const`/`comptime`/`static_assert`, `defer`, invariância de coleções e exaustividade de `match`.
- **Limite de Escopo Conhecido:** O `selfhost/` emite apenas assembly GAS x86-64 nativo; emissão de LLVM IR, `--lsp` e `--dap` permanecem exclusivos do driver C++ `hphlc`.
