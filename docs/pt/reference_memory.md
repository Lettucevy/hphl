# Modelo de Memória, Políticas & GC Geracional (`1.8.0-dev`)

> [!WARNING]
> **PRÉ-LANÇAMENTO EXPERIMENTAL (`1.8.0-dev` · ABI `200`):** Os detalhes internos do GC geracional, tipos unboxed e análise de escape continuam em evolução antes da `2.0.0`. Consulte [`reference_abi.md`](reference_abi.md) para garantias binárias do header GC de 8 bytes e C-stride.

O HP-HL adota uma arquitetura de gerenciamento multi-paradigma de memória que combina velocidade de execução no metal (semelhante a C e C++) com tipos de valor unboxed (`Span<T>`, `Option<T>`, `Result<T, E>`), análise de escape interprocedimental, verificação estática `@nogc`/`[[no_gc]]` e um **Coletor de Lixo Geracional thread-safe (`ABI 200`)** com header de 8 bytes, Minor GC `O(young + remembered)`, safepoints STW cooperativos, Major GC incremental (`gc_step_us`) e SSO para strings curtas (≤ 23 B).

---

## 1. Políticas de Armazenamento Explícitas

O desenvolvedor pode definir explicitamente o tempo de vida de qualquer variável ou objeto:

- **`stack`**: Alocação direta no frame da pilha (`%rsp`). Sem cabeçalhos de GC, zero custo de alocação e liberação instantânea ao sair do escopo.
- **`heap`**: Alocação gerenciada pelo Garbage Collector geracional (`ABI 200`, header de 8B, raízes TLS thread-safe com coordenador e Major GC incremental). Ideal para grafos de objetos complexos e hierarquias de classes.
- **`arena`**: Bump allocator por frame. Múltiplas alocações sequenciais contíguas liberadas em bloco no retorno da função em $O(1)$.
- **`pool`**: Reciclagem de memória por classes segregadas de tamanho (bins), evitando fragmentação externa.
- **`shared`**: Contagem de referências atômica thread-safe com liberação determinística assim que a contagem atinge zero.
- **`threadlocal`**: Armazenamento privativo por thread (TLS nativo).

---

## 2. Coletor de Lixo Geracional

Para objetos dinâmicos (`class`, `string`, `list<T>`, `map<K, V>`):

- **Geração Jovem (Nursery):** Novos objetos são criados na área jovem. Coletas menores (*Minor GC*) varrem apenas os objetos novos.
- **Geração Antiga (Tenured):** Objetos sobreviventes são promovidos in-place (`HPHL_HDR_GEN_BIT`).
- **Otimização de Folhas (`HPHL_HDR_NOSCAN_BIT`):** Buffers de bytes, strings e arrays de primitivos são marcados com esta flag, informando ao GC que não contêm ponteiros internos, acelerando a fase de marcação em até 90%.
- **Barreiras de Escrita Inline:** O compilador emite instruções bit-test inline (`btq $49, -8(%rcx)`) para detectar mutações `old -> young`, registrando-as no *remembered set* apenas quando necessário.
- **Layout de Coleções e Largura C (`list<T>` e `Span<T>`):** Conforme o **ADR-0004**, `list<T>` e `Span<T>` operam com a largura nativa C (`typeSizeC`): 4B para `int`/`f32`, 2B para `i16`/`u16`, 1B para `u8`/`char`/`bool`, e tipo base para `enum`. `HphlList` usa a flag determinística `scan`: coleções escalares recebem `HPHL_HDR_NOSCAN_BIT`, eliminando pausas e falsos positivos de rastreamento do GC. `list<Struct>.Slice` e `Span<Struct> = list<Struct>` são rejeitados pelo compilador devido à diferença de representação (boxed handles de 8B na lista vs structs contíguas no Span).

---

## 3. Memória Desgerenciada e Off-Heap

Para pipelines gráficos Vulkan e servidores de alta velocidade, o HP-HL permite alocar buffers de memória bruta completamente fora do alcance do GC utilizando o tipo `ptr` e as primitivas `mem_alloc` e `mem_free`.
