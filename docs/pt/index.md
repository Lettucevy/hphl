# Manual Técnico HP-HL (`1.8.0-dev` Pre-Release)

**ID do Documento:** `HPHL-AFM-INDEX-1.8-PT`  
**Versão do Compilador:** `1.8.0-dev` ([`compiler/src/version.h`](../../compiler/src/version.h))  
**Versão da ABI do Runtime:** `200` ([`runtime/VERSION`](../../runtime/VERSION))  
**Idioma:** **Português (PT-BR)** · [English](../index.md)

> [!WARNING]
> **LIMITAÇÃO OPERACIONAL — PRÉ-LANÇAMENTO EXPERIMENTAL (`1.8.0-dev`) — NÃO PRONTO PARA PRODUÇÃO**
>
> O HP-HL `1.8.0-dev` é um **pré-lançamento em desenvolvimento ativo** rumo à `2.0.0`.
> - **Estabilidade de código-fonte:** Sintaxe, APIs da biblioteca padrão e flags da CLI **não estão congeladas** e podem quebrar entre drops de pré-lançamento.
> - **Estabilidade binária:** A ABI do runtime `200` (header GC de 8 bytes) é incompatível com a `1.0.0` (`ABI 100`) e ainda pode sofrer ajustes antes da `2.0.0`.
> - **Uso proibido:** **Não utilize** a `1.8.0-dev` em produção, sistemas críticos de segurança, financeiros ou de alta confiabilidade.
> - **Notas de lançamento:** Leia [`release_notes_1_8_0_dev.md`](release_notes_1_8_0_dev.md) e [`known_issues.md`](../known_issues.md) antes de avaliar.

---

## Limitações Operacionais & Envelope de Estabilidade

### Matriz de Estabilidade por Subsistema

| Subsistema | Estado (`1.8.0-dev`) | Backends Verificados | Notas Operacionais / Limites Críticos |
| :--- | :---: | :---: | :--- |
| **Núcleo da Linguagem & Tipos (v2)** | **Ativo** | `x64`, `llvm`, `selfhost` | Enums distintos, operador `?`, `match` Maranget, invariância, narrowing estrito, `defer`, `const`/`comptime`. |
| **Structs Layout C, Unions, Bitfields & FFI** | **Ativo** | `x64`, `llvm` | Validado contra ABI C do GCC (`ABI-010`). Referências GC e enums ricos são proibidos em `extern`. |
| **GC Geracional & Runtime ABI `200`** | **Experimental** | `x64`, `llvm`, `aarch64`, `wasm32` | Header 8B, raízes TLS, Major GC incremental. ABI `200` não congelada até `2.0.0`. |
| **Tipos de Valor Unboxed & Análise de Escape** | **Experimental** | `x64`, `llvm` | `Span<T>`, `Option<T>`, `Result<T, E>`, enums ricos e tuplas unboxed; não-escape estático em `arena`/`scratch`. |
| **Coleções Nativas (`list`, `set`, `map`)** | **Experimental** | `x64`, `llvm` | `list<T>` C-width, `list<PodStruct>` contíguo, `set<T>` / `map<K, V>` SwissTable. |
| **Concorrência (`spawn`, `parallel`, `channel`)** | **Experimental** | `x64`, `llvm`, `aarch64` | **Não suportado em `wasm32`** (alvo single-thread). |
| **Tempo Real (`@nogc`, MMIO, Profiler)** | **Experimental** | `x64`, `llvm` | `@nogc`/`[[no_gc]]` verificado estaticamente no call-graph; `now_ns()` monotônico; MMIO volatile. |
| **LLVM `--release` & `--lto`** | **Ativo** | `llvm` (host) | `--lto` exige `-O1+` e host nativo; `--cpu native` não é portável entre CPUs diferentes. |
| **Compilador Self-Hosted (`selfhost/`)** | **Ativo** | Somente `x64` | Ponto fixo bit-a-bit em 3 estágios (`stage2.s == stage3.s`), paridade E2E em 45 alvos. |
| **LSP (`--lsp`) & DAP (`--dap`)** | **Experimental** | Driver `hphlc` | Backend primário do DAP é `x64 --debug`. |

---

## Seções do Manual (Estrutura Estilo Manual de Voo)

### Seção 0 — Limitações Operacionais, Status & Releases
| Documento | Finalidade |
| :--- | :--- |
| [Notas de Pré-Lançamento `1.8.0-dev`](release_notes_1_8_0_dev.md) | Resumo executivo, quebras desde a `1.0.0` e gates de verificação. |
| [Política de Compatibilidade & ABI](compat.md) | Versionamento semântico, regras de breaking changes e ABI `200`. |
| [Backlog Vivo v2 (EN)](../v2-status.md) · [Problemas Conhecidos (EN)](../known_issues.md) | Registro vivo de itens abertos, bugs corrigidos e workarounds. |

### Seção 1 — Arquitetura do Sistema & CLI
| Documento | Finalidade |
| :--- | :--- |
| [Arquitetura do Compilador, Backends & Self-Hosting](reference_architecture.md) | Pipeline de 6 estágios, HIR/MIR, matriz de paridade e bootstrap 3 estágios. |
| [Manual de Referência da CLI (`hphlc`)](reference_cli.md) | Todas as flags, perfis de otimização, compilação cruzada e códigos de saída. |

### Seção 2 — Especificação da Linguagem
| Documento | Finalidade |
| :--- | :--- |
| [Referência Completa da Linguagem](reference_language.md) | Léxico, tipos paramétricos e contextuais, enums v2, structs/classes, generics, `match`, `comptime`, atributos. |

### Seção 3 — Modelo de Memória, GC & Concorrência
| Documento | Finalidade |
| :--- | :--- |
| [Modelo de Memória & GC Geracional](reference_memory.md) | Políticas (`stack`, `heap`, `arena`, `scratch`, `pool`, `shared`), `@nogc`, análise de escape e GC `ABI 200`. |
| [Guia de Performance](performance_guide.md) | Structs vs classes, localidade de cache, SoA e padrões zero-alloc. |

### Seção 4 — ABI Nativa, Layout & FFI
| Documento | Finalidade |
| :--- | :--- |
| [ABI Nativa, Layout de Memória & Garantias Binárias](reference_abi.md) | Tamanhos escalares, struct layout C padrão, `union`, bitfields, `sret`, varargs `...`, calling conventions e proibições FFI. |
| [FFI v2 & Interoperabilidade C](reference_ffi.md) | `extern "lib" { ... }`, `hphl-bindgen` (`libclang`), `callback_bind`, ponteiros brutos e MMIO volatile. |

### Seção 5 — Biblioteca Padrão & Primitivas do Runtime
| Documento | Finalidade |
| :--- | :--- |
| [Biblioteca Padrão (`stdlib`)](stdlib_index.md) | Módulos built-in, matemática, strings, I/O, coleções e rede. |
| [Primitivas do Runtime](stdlib_runtime.md) | Builtins de baixo nível (`gc_*`, `mem_*`, `thread_*`, `now_ns`, `latency_*`, `str_is_sso`). |

### Seção 6 — Procedimentos Normais e de Emergência
| Documento | Finalidade |
| :--- | :--- |
| [Manual de Compilação e Instalação](installation.md) | Como compilar o `hphlc` do código-fonte no Windows, Linux e macOS. |
| [Gerenciamento de Pacotes e Módulos](packages.md) | `.hpproj`, `package.hpkg`, `hphl.lock`, `fetch`/`install`/`publish`. |
| [Diagnósticos & Códigos de Erro](reference_diagnostics.md) | Catálogo de erros do compilador (`E####`) e ações corretivas. |
| [Contenção de Falhas (`crash.log`) (EN)](../CRASH_CONTAINMENT.md) | Procedimento anormal: leitura de `crash.log`, `RuntimeTag`, endereços de falha e stack trace. |
| [Guia de Migração (`1.0.0` → `1.8.0-dev`)](migration.md) | Checklist mecânico de migração para a v2. |

### Seção 7 — Tutoriais, Cookbook & Guias Especializados
| Documento | Finalidade |
| :--- | :--- |
| [HP-HL em 30 Minutos](tutorial_30min.md) | Introdução prática passo a passo à sintaxe, memória e concorrência. |
| [Cookbook de Padrões](cookbook_index.md) | Receitas idiomáticas com `Option`, `Result`, `?`, `defer`, arenas e canais. |
| [Engines de Jogos com Vulkan](vulkan_game_engines.md) | Loops em tempo real, structs Vulkan layout C e frame arenas. |
| [WebAssembly & Integração Web](webassembly.md) | Compilação para `wasm32-unknown-unknown`, interop JS e Canvas. |
| [Licença & Avisos Legais](license.md) | Termos da licença MIT e avisos de terceiros. |
