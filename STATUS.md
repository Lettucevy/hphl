# HP-HL Status (`1.8.0-dev` — Pre-Release rumo à v2)

> [!WARNING]
> **VERSÃO DE PRÉ-LANÇAMENTO EM DESENVOLVIMENTO (`1.8.0-dev`) — NÃO PRONTA PARA PRODUÇÃO.**
> A linguagem, o compilador e a ABI do runtime (`200`) estão em evolução ativa e podem sofrer mudanças incompatíveis antes do marco final `2.0.0`.

**Última modificação:** 2026-12-09  
**Versão atual do compilador:** `1.8.0-dev` ([`compiler/src/version.h`](compiler/src/version.h))  
**Branch de desenvolvimento:** `dev-v2`  
**ABI Runtime:** `200` ([`runtime/VERSION`](runtime/VERSION), [`compiler/src/runtime/runtime.h`](compiler/src/runtime/runtime.h))

---

## Painel de Documentos Canônicos Públicos

| Área | Documento canônico (EN) | Espelho PT-BR | Escopo |
|---|---|---|---|
| **Notas de Pré-Lançamento `1.8.0-dev`** | [`docs/releases/RELEASE_NOTES_v1.8.0-dev.md`](docs/releases/RELEASE_NOTES_v1.8.0-dev.md) | [`docs/pt/release_notes_1_8_0_dev.md`](docs/pt/release_notes_1_8_0_dev.md) | Resumo executivo, limites operacionais e mudanças da versão `1.8.0-dev` |
| **Backlog Vivo da v2** | [`docs/v2-status.md`](docs/v2-status.md) | — | Itens concluídos, em aberto e decisões pendentes até o lançamento final v2 |
| **Bugs Confirmados & Workarounds** | [`docs/known_issues.md`](docs/known_issues.md) | — | Histórico de bugs confirmados, correções e procedimentos de reporte |
| **Arquitetura & Paridade Selfhost** | [`docs/reference/architecture.md`](docs/reference/architecture.md) | [`docs/pt/reference_architecture.md`](docs/pt/reference_architecture.md) | Pipeline HIR/MIR, matriz de backends (x64/LLVM/AArch64/WASM) e paridade `selfhost/` |
| **Referência da CLI (`hphlc`)** | [`docs/reference/cli.md`](docs/reference/cli.md) | [`docs/pt/reference_cli.md`](docs/pt/reference_cli.md) | Flags, alvos de compilação cruzada, modos `--release`/`--lto`/`--lsp`/`--dap` e códigos de saída |
| **ABI Nativa & Layout de Memória** | [`docs/reference/abi.md`](docs/reference/abi.md) | [`docs/pt/reference_abi.md`](docs/pt/reference_abi.md) | Layout C-default, alinhamento, ABI `200`, structs por valor (`sret`), varargs, unions e bitfields |
| **Política de Compatibilidade** | [`COMPAT.md`](COMPAT.md) | [`docs/pt/compat.md`](docs/pt/compat.md) | Regras de breaking changes, versionamento semântico e migração v1 → v2 |

---

## Resumo Técnico do Estado (`1.8.0-dev`)

- **Sistema de Tipos & Linguagem v2:** Enums tipados de primeira classe (`enum E : <base>`, `FromInt`, `FromString`, métodos, `derive Equatable`/`Comparable`), operador `?`, exaustividade de `match` (Maranget), invariância de coleções, `const`/`comptime` CTFE, `defer` completo, sobrecarga de operadores em `struct`, atributos `[[inline]]`/`[[likely]]`/`[[noreturn]]`/`[[nodiscard]]`/`[[no_gc]]`, coleções nativas `set<T>` (SwissTable) e `map<K, V>`.
- **Memória & GC Geracional (ABI `200`):** Header GC enxuto de 8 bytes (suporte até 1.048.575 classes), Minor GC `O(young + remembered)`, safepoints STW cooperativos, Major GC incremental (`gc_step_us`), raízes TLS thread-safe, `Span<T>`/`Option<T>`/`Result<T, E>` unboxed, análise de escape interprocedimental e SSO para strings curtas (≤ 23 bytes).
- **ABI C & FFI:** Structs com layout C por padrão, `union`, bitfields, `[[packed]]`, `[[alignas(N)]]`, structs por valor em `extern` (≤ 8B em registrador, > 8B via `sret`), varargs `...`, calling conventions explícitas, `callback_bind`, `sizeof`/`alignof`/`offsetof` e `hphl-bindgen` via `libclang`.
- **Tooling, Backends & Selfhost:** Backends nativo x64, LLVM (`-O0`..`-O3`, `-Os`/`-Oz`, `--release`, `--lto`, `--cpu`), AArch64 e WebAssembly (`wasm32-unknown-unknown`), servidores `--lsp` e `--dap`, e compilador `selfhost/` com ponto fixo de bootstrap em 3 estágios (`stage2.s == stage3.s`).
- **Critério para v2.0.0 estável:** Conclusão da validação final do Showcase Game sobre a `ProkionEngine` e congelamento da superfície da linguagem/ABI.
