# Modelo de Memória & Políticas de Alocação

O HP-HL adota uma arquitetura de gerenciamento multi-paradigma de memória que combina velocidade de execução no metal (semelhante a C e C++) com a conveniência de um coletor de lixo geracional de baixa latência e alocadores de alta performance.

---

## 1. Políticas de Armazenamento Explícitas

O desenvolvedor pode definir explicitamente o tempo de vida de qualquer variável ou objeto:

- **`stack`**: Alocação direta no frame da pilha (`%rsp`). Sem cabeçalhos de GC, zero custo de alocação e liberação instantânea ao sair do escopo.
- **`heap`**: Alocação gerenciada pelo Garbage Collector geracional. Ideal para grafos de objetos complexos e hierarquias de classes.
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

---

## 3. Memória Desgerenciada e Off-Heap

Para pipelines gráficos Vulkan e servidores de alta velocidade, o HP-HL permite alocar buffers de memória bruta completamente fora do alcance do GC utilizando o tipo `ptr` e as primitivas `mem_alloc` e `mem_free`.
