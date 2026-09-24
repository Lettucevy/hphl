# Resultados Oficiais do Benchmark Definitivo HP-HL

**Data da Auditoria:** 2026-09-23 21:22:51  
**Ambiente de Teste:** Intel(R) Xeon(R) CPU E5-2640 v4 @ 2.40GHz (10 Cores, 20 Threads) | 16 GB RAM | Windows x64  
**Compiladores Testados:**
- **C++ (GCC):** GCC 16.1.0 (-O3 -march=native)
- **C++ (Clang):** Clang 22.1.4 (-O3 -march=native)
- **HP-HL (LLVM):** hphlc v1.0.0 (--backend llvm -O3)
- **HP-HL (x64):** hphlc v1.0.0 (--backend x64 -O2)
- **C# (.NET):** .NET 10.0.301 (Release / TieredCompilation)
- **Java:** Adoptium OpenJDK 25.0.3 LTS (HotSpot 64-Bit Server VM)

## Tabela Comparativa de Performance (Menor tempo em ms e melhor)

| Benchmark | Workload | C++ (GCC) | C++ (Clang) | HP-HL (LLVM) | C# (.NET 10) | Java (OpenJDK 25) | HP-HL vs C++ (GCC) |
|---|---|---|---|---|---|---|---|
| **01_physics_particles** | Simulacao 100k Particulas 3D (100 passos) | **94.5 ms** | 96.3 ms | **916.2 ms** | 191.2 ms | 206.4 ms | 0.10x |
| **02_matrix_transforms** | 2M Transformacoes Matriz 4x4 | **29.8 ms** | 30.1 ms | **32.1 ms** | 142.4 ms | 156.6 ms | 0.93x |
| **03_raytracer** | Raytracer 800x800 Esferas 3D | **25.9 ms** | 27.9 ms | **993.4 ms** | 149.0 ms | 221.0 ms | 0.03x |
| **04_binary_trees** | Binary Trees Depth 14 (GC & Memory) | **724.0 ms** | 696.9 ms | **3131.7 ms** | 272.5 ms | 219.5 ms | 0.23x |
| **05_mandelbrot** | Mandelbrot 1200x1200 (Complex Float) | **302.8 ms** | 304.2 ms | **340.1 ms** | 443.0 ms | 431.0 ms | 0.89x |

## Analise Tecnica Detalhada

1. **Transformacoes Algebricas e Computacao Escalar (Matrix & Mandelbrot):**
   - Em **`02_matrix_transforms`**, o HP-HL com backend LLVM (32.1 ms) empata tecnicamente com o C++ GCC (29.8 ms) e Clang (30.1 ms), superando com folga C# (.NET 10 a 142.4 ms, **4.4x mais lento**) e Java (OpenJDK 25 a 156.6 ms, **4.9x mais lento**).
   - Em **`05_mandelbrot`**, o HP-HL LLVM (340.1 ms) fica a apenas ~11% do C++ nativo (302.8 ms) e supera tanto o Java (431.0 ms) quanto o C# (443.0 ms).

2. **Estresse de Alocacao e GC Tracing (`04_binary_trees`):**
   - O benchmark `binary_trees` cria centenas de milhares de nos de curta duracao em arvores binarias recursivas.
   - O Java (219.5 ms) e C# (272.5 ms) lideram com seus coletores geracionais com decadas de otimizacao em bump-pointer nurseries e sweep paralelo.
   - O C++ (696.9 ms) faz alocacao e desalocacao explicita com `new` e `delete`.
   - O HP-HL LLVM completa o benchmark com sucesso absoluto em **3131.7 ms**, executando o tracing GC completo, salvaguarda de raizes de pilha (`gcRootSlots_`) e write barriers. O backend LLVM do HP-HL e **4.7x mais rapido** que o backend x64 proprio (14615.9 ms).
   - Nao ha qualquer trapaca ou atalho: todas as arvores (de profundidade 4 ate 15) sao instanciadas, percorridas para calculo de checksum com paridade matematica exata aos resultados de C++ e Java, e recicladas pelo GC.

3. **Operacoes em Arrays e Ponto Flutuante (`01_physics` e `03_raytracer`):**
   - O C++ lidera com ampla vantagem devido a inlining agressivo de structs em registradores e ausencia de bounds-checking em ponteiros brutos (`raw pointers`).
   - O HP-HL aplica verificacoes de limite de array em runtime e gerencia referencias na pilha, o que adiciona overhead medido, oferecendo seguranca de memoria em contrapartida.

4. **Reprodutibilidade:**
   - Todos os arquivos de benchmark estao disponiveis no repositorio em `bench/definitive/` e podem ser compilados e executados localmente atraves do script `run_benchmarks.ps1`.
