# HP-HL `1.8.0-dev` — Notas de Pré-Lançamento (Pre-Release)

**Tag de Referência:** `v1.8.0-dev`  
**Data:** 2026-12-09  
**Versão do Compilador:** `1.8.0-dev` ([`compiler/src/version.h`](../../compiler/src/version.h))  
**Versão da ABI do Runtime:** `200` ([`runtime/VERSION`](../../runtime/VERSION))  
**Classificação de Estabilidade:** **PRÉ-LANÇAMENTO EXPERIMENTAL — NÃO PRONTO PARA PRODUÇÃO**

> [!WARNING]
> **LIMITAÇÃO OPERACIONAL — NÃO UTILIZE EM PRODUÇÃO**
>
> A versão `1.8.0-dev` é um **pré-lançamento de desenvolvimento** que consolida a nova arquitetura v2, o GC geracional (`ABI 200`), a ABI nativa C-default, tipos de valor unboxed e garantias estáticas de solidez. Como a linguagem ainda passa por mudanças constantes rumo à `2.0.0`, **sintaxe, biblioteca padrão, flags da CLI e a ABI do runtime (`200`) NÃO estão congeladas**.
>
> Utilize `1.8.0-dev` estritamente para avaliação técnica, prototipagem, benchmarks, pesquisa de compiladores e feedback.

---

## 1. Resumo Executivo

A `1.8.0-dev` representa um salto geracional completo sobre a `1.0.0`, redesenhando o compilador (`hphlc`), o runtime (`libhphl_rt.a`) e o compilador self-hosted (`selfhost/`) em quatro pilares:

1. **ABI Nativa C-First Determinística:** Toda `struct` usa layout C por padrão; escalares nativos (`int`/`float` 4B, `double` 8B, `char` unsigned 1B), `union`, bitfields, `[[packed]]`, `[[alignas(N)]]`, struct por valor (`sret`), varargs `...`, convenções de chamada explícitas e bindgen via `libclang` validados em nível binário contra C compilado pelo GCC.
2. **GC Geracional & Runtime ABI `200`:** Header GC enxuto de 8 bytes (até 1.048.575 classes), Minor GC `O(young + remembered)`, safepoints STW cooperativos, Major GC incremental (`gc_step_us`), raízes TLS thread-safe e Small String Optimization (SSO ≤ 23 bytes).
3. **Tipos Unboxed Zero-Cost & Binários Enxutos:** `Span<T>` unboxed, `Option<T>` / `Result<T, E>` com niche optimization, enums ricos e tuplas unboxed, análise de escape interprocedimental, inlining/devirtualização em HIR e modo `--release` com dead-stripping (redução de ~95% em executáveis mínimos).
4. **Solidez do Sistema de Tipos & Ergonomia v2:** Enums tipados (`enum E : u8`, `FromInt`, `FromString`, métodos, `derive Equatable`/`Comparable`), operador `?`, exaustividade de `match` (Maranget), invariância de coleções, rejeição estrita de narrowing implícito, `const`/`comptime` CTFE, `defer` completo, sobrecarga de operadores em `struct` e coleções nativas `set<T>` (SwissTable) / `map<K, V>`.

---

## 2. Mudanças Incompatíveis em Relação à `1.0.0`

> [!CAUTION]
> **Quebra de ABI e Código-Fonte:** Binários e objetos compilados na `1.0.0` (`ABI 100`) são **incompatíveis** com a `1.8.0-dev` (`ABI 200`). O runtime aborta na inicialização em caso de divergência de ABI.

| Área | Comportamento `1.0.0` | Comportamento `1.8.0-dev` | Migração |
| :--- | :--- | :--- | :--- |
| **ABI do Runtime** | `100` (header GC 16B) | `200` (header GC 8B) | Recompilar todos os módulos e bibliotecas |
| **Tipagem de Enum** | `E.A` tinha tipo `int` | `E.A` tem tipo distinto `E` | Usar `(int)e`, `(E)n` ou `E.FromInt(n)` |
| **`print` / `toString` de Enum** | Imprimia a tag numérica | Imprime o nome da variante | Usar `(int)e` para obter o inteiro |
| **`==` / `!=` em Enum Rico** | Comparava apenas a tag | Erro de compilação sem `derive Equatable` | Adicionar `derive Equatable` ou usar `match` |
| **Layout de `struct`** | Slots 8B sem `[layout(C)]` | Layout C por padrão (`int`/`float` = 4B) | Validar offsets FFI com `sizeof`/`offsetof` |
| **Conversões Narrowing** | Permitidas implicitamente em alguns casos | Erro de compilação (`i64` → `i32`, etc.) | Usar cast explícito `(i32)x` |
| **Exaustividade de `match`** | Matches parciais podiam passar | Erro de compilação (algoritmo Maranget) | Cobrir todas as variantes ou adicionar `_ => { }` |
| **Invariância de Coleções** | `list<T>` covariante em alguns casos | `list<T>` invariante | Alinhar o tipo exato do elemento |

Consulte [`COMPAT.md`](../../COMPAT.md), [`compat.md`](compat.md) e [`migration.md`](migration.md) para o checklist mecânico de migração.

---

## 3. Estado de Verificação na `1.8.0-dev`

| Gate de Verificação | Estado | Observações |
| :--- | :--- | :--- |
| **Bootstrap Selfhost 3 Estágios** | Verificado | Convergência bit-a-bit (`stage2.s == stage3.s`), paridade E2E em 45 alvos |
| **ABI C Nativa E2E (`ABI-010`)** | Verificado | Validado contra `c_probe.c` compilado pelo GCC (x64 e LLVM) |
| **ProkionEngine (Harness de Validação)** | Verificado | 110/110 checks debug + 20/20 checks release (x64 e LLVM) |
| **Validação Final Showcase Game (`SH-003`)** | **Em aberto** | Critério obrigatório antes do congelamento da `2.0.0` |

---

## 4. Limitações Conhecidas e Itens em Aberto

- **Volatilidade de API/Sintaxe:** Recursos marcados como *Experimental* na [Matriz de Estabilidade](index.md#matriz-de-estabilidade-por-subsistema) podem mudar de assinatura ou semântica antes da `2.0.0`.
- **Reflexão de Enums Ricos no Inspector:** Enums ricos permanecem omitidos da reflexão em tempo de execução no Inspector (decisão aberta em [`docs/v2-status.md`](../v2-status.md)).
- **Sem Instaladores Pré-Compilados no Repositório:** Compile o `hphlc` a partir do código-fonte seguindo [`installation.md`](installation.md).
- **Reporte de Bugs:** Inclua `hphlc --version`, backend (`x64` ou `llvm`), flags de otimização, reprodutor mínimo e o arquivo `crash.log` (ver [`docs/CRASH_CONTAINMENT.md`](../CRASH_CONTAINMENT.md)).
