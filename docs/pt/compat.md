# Política de Compatibilidade e Versionamento (`1.8.0-dev` Pre-Release)

> [!WARNING]
> **PRÉ-LANÇAMENTO EXPERIMENTAL (`1.8.0-dev`) — NÃO PRONTO PARA PRODUÇÃO.**
> A versão atual `1.8.0-dev` está em evolução constante rumo à `2.0.0`. Sintaxe, APIs da biblioteca padrão, flags da CLI e a ABI de runtime `200` **não estão congeladas** e podem sofrer mudanças incompatíveis entre drops de pré-lançamento.

Para a política completa de breaking changes e migração da v2, consulte [`../../COMPAT.md`](../../COMPAT.md), [`../v2-status.md`](../v2-status.md) e [`release_notes_1_8_0_dev.md`](release_notes_1_8_0_dev.md).

---

## Tabela de Versões Atuais (`1.8.0-dev`)

| Componente | Versão Atual | Fonte Canônica |
| :--- | :---: | :--- |
| Compilador (`hphlc`) | `1.8.0-dev` | [`compiler/src/version.h`](../../compiler/src/version.h) |
| ABI do Runtime | `200` | [`runtime/VERSION`](../../runtime/VERSION) · [`compiler/src/runtime/runtime.h`](../../compiler/src/runtime/runtime.h) |
| Especificação da Linguagem | `1.8.0-dev` | [`reference_language.md`](reference_language.md) |
| Especificação ABI Nativa | `1.8.0-dev` | [`reference_abi.md`](reference_abi.md) |

---

## Garantias de Estabilidade

- **Durante pré-lançamentos (`-dev`):** Sem garantia de congelamento de sintaxe ou ABI; toda quebra relevante é documentada em [`../../COMPAT.md`](../../COMPAT.md) e [`migration.md`](migration.md).
- **Verificação Automática de ABI:** Binários compilados para a ABI `100` (`1.0.0`) são rejeitados na inicialização pelo runtime `ABI 200` (`1.8.0-dev`), prevenindo corrupção silenciosa de memória.
- **A partir do lançamento estável `2.0.0`:** O projeto retomará garantias estritas de SemVer 2.0.0 para versões `2.x.y`.
