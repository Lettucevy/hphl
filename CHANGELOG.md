# Changelog

All notable changes to the HP-HL project are documented here. The format follows [Keep a Changelog](https://keepachangelog.com/) and the project adheres to [Semantic Versioning 2.0](COMPAT.md).

> **Tip:** Active work toward v2 (`1.8.0-dev` pre-release) is tracked below and in [`docs/v2-status.md`](docs/v2-status.md) / [`COMPAT.md`](COMPAT.md). Older sprint entries are kept below for history.

---

## [1.8.0-dev] — Pre-Release (2026-12-09)

> [!WARNING]
> **Experimental Pre-Release — Not Ready for Production.** Syntax, standard library APIs, and Runtime ABI `200` may still change before `2.0.0`. See [`docs/releases/RELEASE_NOTES_v1.8.0-dev.md`](docs/releases/RELEASE_NOTES_v1.8.0-dev.md).

### Summary of `1.8.0-dev` Milestone (since `1.0.0`)

- **Generational GC & Runtime ABI `200` (`GC-001`..`007`):** Lean 8-byte GC object header (20-bit `classId`, up to 1,048,575 classes), `O(young + remembered)` Minor GC, cooperative STW safepoints, incremental Major GC (`gc_step_us`), TLS roots, background TLAB pre-zeroing.
- **Unboxed Value Types & Escape Analysis (`MEM-001`..`009`):** Unboxed `Span<T>`, niche-optimized `Option<T>` / `Result<T, E>`, unboxed rich enums & tuples, zero-alloc stateless closures, shadow-stack elision, interprocedural escape analysis + static non-escape for `arena`/`scratch`/`Span`.
- **Codegen Optimizations & Lean Binaries (`CG-001`..`007`, `BIN-001`..`003`):** Inline bounds checks, LLVM TBAA & `internal` linkage, HIR inlining + devirtualization, modular `libhphl_rt.a`, `--release`, `--strip`, `--split-debug`, `--cpu=x86-64-v2`, `-Os`/`-Oz`.
- **Language v2 & Soundness (`EDGE-001`..`007`, `LANG-V2-001`..`005`):** Maranget match exhaustiveness, container invariance, strict integer narrowing & `ptr`, sound return/uninit/null dataflow, full `defer` unwinding, struct operator overloading, methods in `enum`, `const`/`comptime` CTFE + `.rodata`, codegen attributes (`[[inline]]`, `[[likely]]`, `[[noreturn]]`, `[[nodiscard]]`), native SwissTable `set<T>` + typed `map<K, V>`.
- **High-Performance Runtime (`RT-V2-001`..`006`):** Lock-free Chase-Lev work-stealing deque, inline `list<T>` fast-path + contiguous `list<PodStruct>`, `O(1)` string length + `.rodata` interning + `hphl_str_concat_n`, Win64 64-bit `SOCKET` + IOCP/epoll hardening.
- **Selfhost 3-Stage Fixed Point:** `selfhost/` compiles under v2 with bit-for-bit 3-stage bootstrap convergence (`stage2.s == stage3.s`) and 45-target E2E parity.
- **Public Documentation Overhaul:** Bilingual (EN/PT-BR) aviation-grade technical manuals covering architecture, CLI, native ABI, language spec, memory/GC, FFI, and operating limitations.

### Added — Linguagem v2 & Ergonomia

- **Serialização de Enums e Introspecção de Nomes (`FromString`, `Name`, `ToString`, `Names`)**:
  - `Enum.FromString(str)`: converte uma string no variante correspondente de um enum simples, retornando `Option<Enum>` (`Some(v)` se encontrado, `None` se inválido). Enums ricos são rejeitados em compilação.
  - `e.Name()` e `e.ToString()`: retornam o nome textual da variante como `string` para enums simples e ricos.
  - `Enum.Names()`: retorna um array `string[N]` com todas as variantes declaradas do enum (simples ou rico).
  - Testes: `tests/positive/enum_serialization.hphl`, `tests/negative/erro_enum_from_string_rich.hphl`.
- **Operador de Propagação `?` (Try Operator)**:
  - Operador posfixo `?` para desembrulho ergonômico e retorno antecipado em `Option<T>` e `Result<T, E>`.
  - `Option<T>`: desembrulha `Some(v)` em `v` ou retorna `None` imediatamente na função (que deve retornar `Option`).
  - `Result<T, E>`: desembrulha `Ok(v)` em `v` ou retorna `Err(e)` imediatamente na função (que deve retornar `Result` com tipo de erro compatível).
  - Paridade total entre backends x64 nativo e LLVM/IR, incluindo suporte a unwraps de escalares e floats em chamadas de função.
  - Testes: `tests/positive/try_operator.hphl`, `tests/negative/erro_try_err_mismatch.hphl`, `tests/negative/erro_try_ret.hphl`, `tests/negative/erro_try_tipo.hphl`.

### Added — Tipos Escalares, Layout C e ABI FFI

- **Struct por valor em `extern` C (`ABI-001`)**:
  - Passagem e retorno de structs C por valor em funções `extern`.
  - Classificação de registradores conforme a ABI Windows x64 e System V: structs <= 8B (1, 2, 4, 8 bytes) passadas e retornadas por valor como escalares inteiros (`RCX`, `RDX`, `R8`, `R9` e `RAX`); structs > 8B passadas por referência de cópia e retornadas via ponteiro oculto.
  - Alocação e empacotamento gerenciado via `hphl_shared_alloc_pod_copy` no retorno para integração nativa transparente com a semântica de valores do HP-HL.
  - Validação semântica estrita: structs contendo referências gerenciadas pelo GC (`string`, `list`, `map`, `class`) são rejeitadas em compilação (`erro_abi_struct_gc.hphl`).
  - Testes: `tests/positive/abi_struct_by_val.hphl`, `tests/negative/erro_abi_struct_gc.hphl`.
- **Funções C Variádicas `...` (`ABI-004`)**:
  - Suporte ao token `...` como último parâmetro em declarações `extern` (`extern "msvcrt" int printf(string fmt, ...);`).
  - Verificação semântica de aridade mínima (`argc >= fixed`) e validação de compatibilidade FFI dos argumentos variádicos.
  - Promoção de argumentos padrão da linguagem C: floats promovidos para `double`, inteiros menores que 32 bits promovidos para `i32` no LLVM e x64.
  - Windows x64 ABI: argumentos variádicos de ponto flutuante nos primeiros 4 slots são duplicados tanto nos registradores XMM quanto nos registradores inteiros correspondentes (`RCX`, `RDX`, `R8`, `R9`) para compatibilidade total com `va_arg` lendo o shadow space.
  - Emissão de assinatura callee no LLVM IR com opaque pointers: `call <retTy> (<fixed>, ...) @fn(<args>)`.
  - Testes: `tests/positive/abi_varargs.hphl`, `tests/negative/erro_varargs_non_extern.hphl`.
- **Convenções de Chamada Explícitas (`ABI-008`)**:
  - Atributos `[[cdecl]]`, `[[stdcall]]`, `[[fastcall]]`, `[[win64]]` / `[[ms_abi]]` e `[[sysv64]]` / `[[sysv_abi]]` suportados em funções e blocos `extern`.
  - Emissão de modificadores de calling convention no backend LLVM (`ccc`, `x86_stdcallcc`, `x86_fastcallcc`, `win64cc`, `x86_64_sysvcc`), com fallback target-aware para compilação cruzada (ex: AArch64 e WASM).
  - Testes: `tests/positive/abi_calling_conv.hphl`.
- **Bindgen Automatizado via libclang (`ABI-009`)**:
  - Gerador de bindings C para HP-HL (`tools/hphl-bindgen/hphl_bindgen.py`) baseado na AST do Clang (`clang.cindex`).
  - Mapeamento de tipos primitivos C, ponteiros opacos (`using Name = ptr;`), structs `[layout(C)]`, bitfields (`: <width>`), buffers inline (`fixed T[N]`), uniões e blocos `extern "lib" { ... }` com detecção de convenções de chamada e varargs `...`.
  - Flag `--emit-checks` para geração de `static_assert(sizeof(...) == ..., "...")` e `static_assert(offsetof(...) == ..., "...")` conferindo layout binário em compilação.
  - Testes: `tests/positive/bindgen_generated.hphl`.
- **Verificação de ABI Nativa contra Compilador C Real (`ABI-010`)**:
  - Suite de validação binária de ponta a ponta contra biblioteca dinâmica C compilada pelo GCC (`tests/native_abi/c_probe.c`).
  - Cobertura de struct por valor (escalares <= 8B em registradores inteiros e retorno em `RAX`), structs > 8B via ponteiro de retorno oculto `sret` no primeiro argumento (`%rcx`), bitfields, uniões, varargs e trampolins de callbacks (`callback_bind`).
  - Suporte completo no backend x64 e LLVM com linking dinâmico automatizado pelo executor de testes `tools/test.ps1`.
  - Testes: `tests/positive/abi_c_native_e2e.hphl`.

- **Controle de afinidade, prioridade e micro-sleep de threads (`RT-003`)**: Builtins de gerenciamento de threads nativas do sistema operacional: `thread_id()`, `thread_set_affinity(mask)`, `thread_get_affinity()`, `thread_set_priority(prio)` (suportando prioridades normal, alta e tempo real) e `thread_get_priority()`, além de `sleep_us(micros)` para pausas submilisegundo de alta precisão (`tests/positive/thread_control.hphl`).
- **Profiler e monitoramento de latência em tempo real (`RT-006`)**: Coletor de métricas de latência com buffer circular (`compiler/src/runtime/rt/latency.c`), provendo estatísticas detalhadas de execução: contagem de amostras, mínimo, máximo, média acumulada, detecção de prazos estourados (`latency_set_deadline`, `latency_deadlines_exceeded`) e cálculo estatístico de percentis `latency_p50_ns`, `latency_p90_ns` e `latency_p99_ns` (`tests/positive/latency_profiler.hphl`).
- **Atributos de layout C `[[packed]]` e `[[alignas(N)]]` (`ABI-007`)**: Structs agora suportam layout empacotado sem bytes de preenchimento (`align = 1` para todos os campos e tamanho exato da soma dos membros) ou alinhamento customizado de potência de 2. Integrado na análise semântica (`layoutClass`), operadores `sizeof`/`alignof`/`offsetof` e emissão LLVM/x64 (`tests/positive/packed_struct.hphl`, `tests/positive/alignas_struct.hphl`).
- **Relógio monotônico de alta precisão (`now_ns()`, `clock_monotonic_ns()`, `RT-004`)**: Primitivas built-in de carimbo de tempo monotônico em nanossegundos baseadas em `QueryPerformanceCounter` (Windows) e `CLOCK_MONOTONIC` (POSIX), com cálculo decomposto em quociente/resto para prevenir overflow de 64 bits durante longos períodos de uptime (`tests/positive/clock_monotonic.hphl`).
- **Acessos diretos volatile e barreira de memória MMIO (`RT-005`)**: Família de builtins `mem_poke_volatile_u8`/`u16`/`u32`/`u64`, `mem_peek_volatile_u8`/`u16`/`u32`/`u64` e `mem_barrier()`. Garante que operações de leitura e escrita em mapeamento de hardware/MMIO não sofram reordenação ou eliminação pelo otimizador (`tests/positive/volatile_mmio.hphl`).
- **Matriz de conformidade de ABI e layout C (`TEST-001`)**: Cobertura completa de `sizeof`, `alignof` e `offsetof` para escalares nativos, aliases contextuais (`i8..i64`, `u8..u64`, `f32`, `f64`, `byte`, `ptr`), enums com tipo base explícito (`u8`, `i16`, `i64`), structs naturais C e structs packed (`tests/positive/abi_layout_matrix.hphl`).
- **Unions C (`ABI-002`)**:
  - Palavra-chave `union` para declaração de tipos compostos com layout C e sobreposição em offset zero (`offsetof(U, field) == 0`).
  - Tamanho da union calculado pelo tamanho máximo de seus campos alinhado ao maior requisito de alinhamento (`sizeof`, `alignof`).
  - Rejeição semântica estrita de tipos gerenciados pelo GC (`string`, `list`, `map`, `class`) dentro de unions.
  - Testes: `tests/positive/abi_union.hphl`, `tests/negative/erro_union_gc.hphl`.
- **Bitfields em Structs C (`ABI-003`)**:
  - Declaração de largura de bits via sintaxe `<type> <name> : <width>;`.
  - Empacotamento consecutivo em unidades de armazenamento nativas C (1, 2, 4 ou 8 bytes).
  - Leitura e escrita com manipulação de bits (shift, máscara e extensão de sinal para campos signed) implementada em x64 e LLVM.
  - Testes: `tests/positive/abi_bitfields.hphl`.
- **Callbacks com Contexto / Userdata (`ABI-006`)**:
  - Builtin `callback_bind(&target, userdata)` que aloca um trampoline C pré-compilado seguro para injetar o contexto como primeiro parâmetro.
  - Permite passar funções HP-HL com dados associados para APIs C que exigem ponteiros de função puros sem registro global.
  - Testes: `tests/positive/abi_callbacks.hphl`.
- **Small String Optimization — SSO**:
  - Buffer de anel TLS (128 slots x 32 bytes) para strings curtas <= 23 bytes geradas dinamicamente (`from_int`, `from_float`, `from_bool`, `from_char`, `sub_str`, `concat`).
  - Redução drástica de overhead de alocação no heap do GC para strings efêmeras, com verificação via `str_is_sso` e liberação no-op.
  - Testes: `tests/positive/sso_strings.hphl`.
- **Blocos FFI `extern "lib" { ... }`**: Suporte ao agrupamento de múltiplas assinaturas de funções C sob um mesmo bloco de biblioteca nativa, com normalização automática de extensões (`.dll`, `.lib`, `.so`, `.dylib`) para os flags do linker (`-l<lib>`) em todos os backends (`tests/positive/extern_block.hphl`).
- **Controle de ciclo de vida do GC em código (`gc_disable()`, `gc_enable()`, `gc_collect()`)**: Builtins expostos no runtime e `stdbuiltins.cpp` permitindo desabilitar temporariamente coletas automáticas durante trechos sensíveis a jitter/latência e acionar coletas manuais sob demanda (`tests/positive/gc_control_builtins.hphl`).
- **Atributo de tempo real `[[no_gc]]` / `@nogc` (`RT-002`)**: Validação semântica estrita para funções de tempo real. Proíbe alocação no heap gerenciado (`new Class()`, `new list`, `new map`, `new channel`, arrays dinâmicos), concatenações de string (`+`), `spawn` e chamadas a funções comuns sem o atributo `[[no_gc]]` (`tests/positive/nogc_attribute.hphl`, `tests/negative/erro_nogc_alloc.hphl`, `tests/negative/erro_nogc_call.hphl`).
- **Coleções C-Width e Stride nativo C (`LANG-009`, `LANG-014`, `LANG-017`, `LANG-018`, `LANG-019`, `TEST-002`, `TEST-008`, ADR-0004)**: `list<T>` e `Span<T>` operam com largura C nativa na memória (`4B` para `int`/`f32`, `2B` para `i16`, `1B` para `u8`/`char`/`bool`, tipo base para `enum`). `HphlList` no runtime (`collections.c`) aloca com `listElemSize` e marca o buffer com `HPHL_HDR_NOSCAN_BIT` para tipos escalares, eliminando pausas e varredura desnecessária do GC. `runtime/img/img.c` migrado para `uint32_t*`/`int32_t*` e alocação `_elem(4, 0)`. `list<Struct>.Slice` e `Span<Struct> = list<Struct>` são rejeitados pelo compilador para prevenir acessos desalinhados entre handles de lista (8B) e structs contíguas (layout C). Backends x64 e LLVM totalmente sincronizados para inicializadores literais locais/globais e fatiamento.
- **Aliases escalares contextuais built-in (`LANG-004`, `LANG-007`, `LANG-012`)**: Suporte nativo a aliases escalares (`i8`, `i16`, `i32`, `i64`, `u8`, `u16`, `u32`, `u64`, `f32`, `f64`, `byte`, `usize`, `isize`) e tipos C target-aware (`c_char`, `c_short`, `c_int`, `c_long`, `c_longlong`, `c_uchar`, `c_ushort`, `c_uint`, `c_ulong`, `c_ulonglong`, `c_size_t`, `c_ssize_t`, `c_ptrdiff_t`, `c_intptr_t`, `c_uintptr_t`, `c_float`, `c_double`, `c_wchar_t`) no compilador C++ (`hphlc`) e no compilador selfhost (`selfhost/`).
- **`char` sempre unsigned (`LANG-005`)**: Semântica de caractere unsigned (`0..255`) garantida em todos os backends (`movzbl` no x64, zext no LLVM).
- **Enums com tipo base explícito e suporte FFI (`LANG-006`, `ABI-005`)**: Sintaxe `enum E : <tipo-base>` (`u8`, `i16`, `i32`, `i64`, `byte`, etc.). Enums simples são representados em 4B (`i32`) por padrão ou na largura explícita e são aceitos como parâmetros e retornos em declarações `extern` C. Enums ricos continuam estritamente rejeitados em FFI.
- **Structs com layout C por padrão (`LANG-010`)**: Toda declaração `struct` agora utiliza layout C por padrão (`isLayoutC = true`), com empacotamento e alinhamento naturais de C (`int`/`float` 4B, `char`/`bool` 1B, `double` 8B). O GC varre recursivamente referências gerenciadas dentro de structs de valor.
- **Operadores de layout em tempo de compilação (`LANG-011`)**: Operadores `sizeof(T)`, `alignof(T)` e `offsetof(T, membro)` avaliados como constantes de compilação para tipos primitivos, enums, structs e arrays fixos nos backends x64 e LLVM.
- **Consistência de assinaturas FFI no LLVM (`AUDIT-004`)**: `llvmFfiType` aplicado consistentemente tanto na emissão de `declare` quanto em `call` para funções `extern`, normalizando corretamente tipos estreitos (`i8`/`i16`/`i32`).

### Fixed — v2 & Runtime

- **GC thread-safe entre tasks `spawn`**: Raízes do GC e mark stacks agora são thread-local (`HPHL_THREAD_LOCAL HphlThreadRoots`) encadeadas globalmente sob o mutex do coordenador do GC (`hphl_gc_lock()`). Varreduras minor/major agora inspecionam as raízes de todas as threads ativas. Removida alocação espúria de GC na instrução `lock (this)` no irgen (`compiler/src/irgen/irgen.cpp`). `tests/positive/threads.hphl` agora executa 100% confiável no backend x64 e LLVM sem crash `0xC0000374`.
- **Igualdade estrutural de valor para enums ricos (`derive Equatable`)**: Enums com payload (e `Option`/`Result`) agora suportam `derive Equatable` (prefixo ou posfixo), sintetizando comparadores recursivos que verificam tag e payloads. Comparações `==`/`!=` em enums ricos sem `derive Equatable` agora geram erro claro de compilação em vez de comparar apenas a tag. Regressões: `tests/positive/rich_enum_eq.hphl` e `tests/negative/rich_enum_eq_no_derive.hphl`.

### Changed — v2: enum vira tipo de verdade (breaking)

> **v2 em andamento.** Sem data ou previsão: só é lançada quando o
> ProkionEngine estiver pronto. Esta lista é um backlog vivo — itens entram
> conforme aparecem e são marcados como concluídos quando finalizados. Veja
> [`docs/v2-status.md`](docs/v2-status.md).

- **`E.A` passa a ter tipo `E`.** Não há conversão implícita entre `int` e
  enum em nenhuma direção: `Dia d = 0;` e `int n = d;` viram erro de
  compilação. Migração: `(int)d` para enum -> int (enum simples), e
  `E.FromInt(n)` + `match` (ou nomear a variante) para int -> enum.
- **`==`/`!=` só entre o mesmo enum.** Comparação entre enums diferentes é
  erro. Ordenação (`<`, `>`, `<=`, `>=`) exige `derive Comparable` no enum.
- **Aritmética, `++`/`--`, `~` e negação unária em enum são erro.** Use
  `(int)e` antes da operação.
- **`switch` aceita enum simples e labels por nome de variante.** Labels como
  `Dia.SEG` e `Mod.Dia.SEG` resolvem para a tag; tags inteiras continuam
  aceitas e `case -1:` funciona em switch de inteiro. Label de outro enum,
  variante inexistente ou label de enum em switch de inteiro são erro. Enum
  rico é rejeitado como sujeito (`match`). Teste:
  `tests/positive/switch_enum_names.hphl` + 3 negativos; o positivo entrou no
  corpus e2e do selfhost.
- **Labels duplicados de `switch` viram erro.** A comparação é pelo valor
  resolvido: `case 0:` + `case Dia.SEG:` (quando `SEG == 0`) e duas variantes
  alias com o mesmo valor são rejeitadas nos dois compiladores. Testes:
  `tests/negative/erro_switch_case_duplicado.hphl` e
  `erro_switch_case_duplicado_alias.hphl`.
- **Selfhost: mesma gramática de label de `switch`.** O parser do selfhost
  aceitava qualquer expressão (`case (Dia.SEG):`, `case 1 + 1:`) enquanto o
  `hphlc` só aceita inteiro ou `Enum.Variante`; agora o selfhost também
  restringe. O driver passou a sair com código != 0 em erro semântico ou fonte
  ausente (antes retornava 0), e o e2e apaga `selfhost_demo.s` antes de cada
  alvo: um erro sem gerar assembly não pode mais reutilizar o `.s` anterior.
- **`print`/`toString`/concatenação imprimem o NOME da variante** (aliases
  mantêm o primeiro nome; enum rico ignora o payload). Para a tag numérica,
  use `(int)e`.
- **`(E)n` passa a existir na superfície.** `Dia d = (Dia)n;` converte um
  inteiro para enum **simples** (sem checagem, por design); `(Mod.Dia)n`
  também funciona, e `(Dia)d` para o mesmo enum é no-op. `(T)(expr)` só é cast
  quando `T` é declarado no arquivo, então `(f)(2)` continua sendo chamada de
  um valor função. Rejeitados: enum rico ↔ número, enum ↔ `float`/`double`,
  enum ↔ outro enum, `(Classe)` de não-referência e tipo desconhecido. O alvo
  resolvido do cast passou a ser gravado na AST: o LLVM usava o `Type` do
  parser (`Kind::Class` para `(Dia)n`) e emitia `ptr` onde esperava `i64`.
  Teste: `tests/positive/cast_enum_surface.hphl` + 6 negativos; o positivo
  entrou no corpus e2e. O selfhost implementa as mesmas regras.
- **Valor de enum aceita expressão inteira constante.** `A = 1 + 1`,
  `B = A + 1`, `C = 1 << 4`, `~0`, `-5`, parênteses e referências a variantes
  **anteriores** do mesmo enum. Chamadas, variáveis, float, divisão por zero e
  referência a variante posterior são erro de compilação. Puramente aditivo:
  enum só com literais mantém os mesmos valores. O selfhost avalia as mesmas
  formas e passou a parsear `<<`/`>>` (o codegen já os suportava); a busca de
  variante usa uma flag em vez do sentinela `-1`, então tags negativas
  funcionam. Teste: `tests/positive/enum_const_values.hphl` + 5 negativos; o
  positivo entrou no corpus e2e (26/26).
- **Enum em `extern`/FFI continua rejeitado**; passe `int` na borda.
- **GC:** enum simples deixou de ser classificado como ponteiro GC (só o
  enum rico guarda célula no heap); `typeMayHoldRef` agora enxerga enum rico.
  Enum rico também é rejeitado como campo de struct `layout(C)`; enum simples
  nesse layout é i32 (4 bytes) nos dois backends — o x64 lia/gravava 8 bytes e
  invadia o campo seguinte.
- **Testes:** `tests/positive/enum_v2_typing.hphl` e 8 negativos novos; o
  runner agora aplica timeout real por teste (180s compilação, 60s execução),
  então a corrida de GC do `threads.hphl` falha em vez de pendurar a suíte.
- **Engine:** ProkionEngine migrado para a tipagem v2 (102/102 checks).
- **Selfhost em paridade (Fase 5):** o selfhost compila sob a v2, aplica as
  mesmas regras (sem int↔enum implícito; `==`/`!=` só mesmo enum; ordem só
  com `derive Comparable`; `switch` rejeita enum rico; cast de enum rico
  rejeitado) e renderiza o nome da variante em `print`/`toString`/concatenação.
  O e2e byte-a-byte voltou a 23/23 e virou gate do CI (sem
  `continue-on-error`); `-Suite selfhost` 4/4. Com o label por nome de
  variante, o cast `(E)n` e as expressões constantes no corpus, o gate está em
  26/26.
- **Sintaxe silenciosa de enum eliminada:** `enum E : T`, enums aninhados e
  enums genéricos agora são erro de compilação; `internal enum` passa a ser
  aplicado (visível só dentro do módulo) e `private`/`protected` em enum de
  nível superior são erro. Antes a sintaxe era aceita e ignorada. O selfhost
  rejeita as mesmas formas; a visibilidade de módulos ainda não é implementada
  no selfhost (gap registrado em `COMPAT.md`).
- **`return (int)e;` corrigido:** o parser tratava qualquer `return (` como
  literal de tupla; agora só é tupla quando há uma vírgula de nível 0. É a
  forma de migração recomendada pela v2, então precisava funcionar.
- **Testes:** `tests/positive/internal_enum.hphl` + `ModEnums.hphl` e 6
  negativos novos. O runner passou a compilar o arquivo real de um teste
  negativo com `import` (antes usava um path fixo em `../positive`, então o
  teste nem lia o próprio arquivo).

### Changed

- **Versão da linguagem em `1.4.0-dev`** (`compiler/src/version.h`, fonte única): `--version`,
  LSP `serverInfo` e `RuntimeTag` do `crash.log` passam a reportar `1.4.0-dev` em vez de
  `1.0.0`. O runtime (`main.c`) inclui `version.h`, então `RuntimeTag` acompanha o
  compilador automaticamente; `version.h` entrou nas dependências de invalidação do
  `runtime.o`/`runtime.bc`. ("v2" no cabeçalho do `crash.log` é só o schema do log,
  não a versão da linguagem.)

### Added

- **`derive Reflectable`**: sintetiza os overrides de reflexão de variáveis
  (`VarNames`, `VarKinds`, `VarGet/VarSet`, `VarGetB/VarSetB`, `VarClassName`)
  em classes: campos públicos `double` (kind 0) e `bool` (kind 1) declarados na
  própria classe; `private` e outros tipos são omitidos. Os slots são marcados
  como virtuais num passe diferido, então a chamada pela referência do tipo base
  despacha para o override (o caso do drawer de scripts do ProkionEngine). Em
  `struct` é erro; instâncias de classes genéricas são ignoradas.

- **`vkCmdDispatchIndirect` (`vulkan` package)**: extern for indirect compute dispatch — ProkionEngine's phase-7 hybrid reflections launch one workgroup per compacted tile from `ActiveReflectionTiles`, reading the `(count,1,1)` u32 dispatch buffer written by the tile classifier.
- **`vk_debug_detach(instance)` builtin**: destroys the validation-layer debug messenger. The messenger is a child of the `VkInstance`, so it must be destroyed before `vkDestroyInstance` (`VUID-vkDestroyInstance-instance-00629`); the vulkan package's context teardown now calls it.

- **`net.Tcp` (`TcpSocket`)**: cliente e listener TCP bloqueantes com timeout, completando o pacote `net` (que so' tinha UDP). O runtime ganhou `hphl_tcp_connect_timeout` (connect nao-bloqueante + `select`), `hphl_socket_set_timeout` (`SO_RCVTIMEO`/`SO_SNDTIMEO`), `hphl_tcp_send_bytes` e `hphl_tcp_recv_bytes` (binario com length explicito, sem `strlen`). `TcpSocket` expoe `ConnectTimeout`, `Listen`, `Accept`, `SendText`, `SendBytes`, `RecvText`, `RecvBytes`, `ReadAll` e `Port()`; um IGD de UPnP que responde ao SSDP mas nao aceita conexao nao trava mais o chamador. Teste: `tests/positive/net_tcp.hphl`.

- **`read_bytes(path, dst, cap) -> int`**: raw binary read into the caller's buffer (`mem_alloc`), returning bytes read and -1 on error. `read_file` truncates at the first NUL (HP-HL strings are NUL-terminated), so no HPHL code could ever see a byte past it — which blocked every binary format (glTF buffers, SPIR-V parsing, PNG decode) at the language level. Sizing goes through the existing `stat` + `json_get("size")` path, and -1 (not 0) on missing/unreadable keeps "not found" distinct from "empty". Test: `tests/positive/read_bytes.hphl` with a committed 32-byte fixture (`byte[i] = (i*17)%256`, NUL-first so `read_file` returns `""`), since no HPHL code can author NUL bytes.
- **`file_hash(path) -> int`**: FNV-1a 64 over the raw file bytes, without materializing the content. Exists because HP-HL `string` is NUL-terminated: `read_file` returns only the chunk before the first zero byte, useless for png/spv/mesh (which start with fixed headers — nearly every PNG in the project would collide on the same hash). Same FNV-1a 64 the hand-written HP-HL code implements over strings, and both sides must agree bit for bit.

### Fixed

- **Pattern de campo de struct lia 8 bytes de um campo `int` (32 bits).** O
  construtor grava o campo com `movl` (4 bytes), mas o lowering do match usava
  `HirLoadAt` com `movq`; os 4 bytes de padding não inicializado faziam
  qualquer padrão com valor falhar (`P(x: 1, y: 2, z: _)` nunca casava; só
  wildcards funcionavam). `HirLoadAt` ganhou `wide`: payload de célula
  (Option/Result/enum rico) é sempre slot de 8 bytes; campo de struct e
  elemento de array/list seguem a largura do tipo, espelhando o store. Bug
  encontrado usando o selfhost como oráculo. Regressão:
  `tests/positive/struct_pattern_fields.hphl` (x64 e llvm).

- **`return` dentro de um braço de bloco do `match` era rejeitado.** O
  `checkMatch` checava os statements dos braços com `void` como tipo de
  retorno, então `match (q) { Q.A => { return 1; } ... }` falhava com
  *"função sem retorno não pode retornar valor"* em código válido — o
  `return` pertence à função que contém o match. Agora os braços usam o
  `returnType` da função corrente (lambdas e `spawn` já desviam antes de
  olhar esse tipo). Teste: `tests/positive/match_return_arm.hphl` (enum e
  inteiro), mesma saída no x64 e no llvm.

- **`enum`: nome de variante duplicado agora é erro; valor negativo agora é
  aceito.** `enum E { A, B, A }` era aceito em silêncio e `findEnumEntry`
  devolvia a primeira ocorrência — `E.A` e o braço de `match` podiam resolver
  entradas diferentes sem nenhum diagnóstico. Valores duplicados (aliases)
  continuam válidos; só o nome precisa ser único. E `Erro = -1` era recusado
  no parser porque o sinal é um token separado, embora a tag sempre tenha
  sido um `i64` com sinal. Testes: `tests/positive/enum_neg_values.hphl` e
  `tests/negative/erro_enum_dup_variant.hphl`.

- **Backend LLVM/IR: o IR e o x64 divergiam em casos que o x64 tratava e o
  IR não.** Fechados 6 bugs cujo sintoma era outro (o `u32` sem truncamento,
  o `addr_of` de struct local, o literal de lista, o array `fixed`, o store
  em elemento de Span, e `list<T>(n)` / `map.Length` sem caso no switch).
  A razão pela qual nenhum aparecia: **o gate rodava só o x64, e só
  verificava "compilou"** — nunca executava o binário do IR.

  Os que vale nomear:

  - **Struct `[layout(C)]` com 8 bytes por campo.** O IR carregava e
    guardava todo campo com `llvmType` (i64 = 8 bytes), mas num struct
    `[layout(C)]` um `u32` ocupa 4. No load, o `sType` vinha junto com o
    padding vizinho; no store, 8 bytes num campo de 4 **piscaram** no
    `u32` vizinho — em `VkSwapchainCreateInfoKHR`, `flags` (+16) e
    `imageUsage` (+20) estão a 4 bytes de distância. Agora a largura vem de
    `typeSizeC` (a mesma fonte do layout), espelhando o x64.
  - **`addr_of` de struct local devolvia o endereço do SLOT, não do BLOCO.**
    O slot do IR guarda o ponteiro do bloco (no x64 o storage é inline no
    slot). `mem_zero(addr_of(info), sizeof(info))` zerava o próprio slot,
    apagando o ponteiro, e a linha seguinte (`info.campo = ...`) achava
    null. O conserto precisou ser específico do consumidor: `addr_of` quer
    o bloco, mas um argumento `ref` de struct quer o slot (o callee carrega
    o slot) — daí o parâmetro `structBlock` em `genLValueAddress`.
  - **`list<T> x = {e1, e2, ...}` não virava lista.** O init é um
    `ArrayLit` (que no IR monta um array) e o bloco genérico do fim do
    `genHirVarDecl` reavaliava o init e guardava o resultado por cima da
    lista. `x.Length` lia o primeiro elemento em vez do count. O x64 tem o
    `return` equivalente.
  - **Escrita em elemento de Span escrevia na célula do span.** O endereço
    do elemento é o ponteiro de DADOS (primeiro campo da célula), não o
    handle; o caminho de store do IR usava o handle, então
    `s1[1] = 999` num `Span<int> s1 = arr[2..6]` não alterava `arr[3]`.
  - **Array `fixed` com stride/load/store do IR (8 bytes) em vez do C (4).**
    `fixed u32 X[8]` dentro de um struct `[layout(C)]` escrevia fora do
    bloco de 36 bytes (heap out-of-bounds). O x64 tinha o caso `isFixed`;
    o IR não.
  - **`HirCallKind::ListNew` e `MapLen` não existiam no IR.** `list<T>(n)`
    caía no caminho de "chamada normal", que precisa de `c->resolved` — e o
    construtor de list não tem função resolvida. A expressão avaliava para
    null.

- **Valor de struct devolvido por método `alwaysinline` virava lixo de pilha**
  (backend IR/LLVM). O IR marca a **definição** do método como `alwaysinline`
  mas **não** marca o call site — então o LLVM não inlineia, o frame do callee
  morre, e o ponteiro devolvido passa a apontar para dado residual da pilha.
  A causa era uma condição em `irgen.cpp` que pulava a cópia do struct no
  `return` quando a função era `alwaysinline` (o x64 copia sempre).

  Sintoma no engine: `EntityManager.Spawn()` devolvia
  `index = 1215764769` (`0x484F4C41` — "ALOH", lixo de pilha) em vez de `0`.
  Como esse índice vira **limite de array** em
  `TransformStore.Ensure`/`NetIdStore.Ensure`
  (`while (sparse.Length <= index)`), um único `Spawn` corrompido fazia a
  lista crescer até 1,2 bilhão de entradas — **loop efetivo infinito**, que
  travava todos os checks do engine em paralelo sem timeout.

  Corrigido: a cópia do struct no `return` acontece sempre, como no x64.

- **Inteiros de largura fixa não eram truncados no backend IR/LLVM**.
  `normalizeUInt` estava **declarado** em `irgen.h` e nunca definido nem
  chamado — o mesmo padrão de declaração morta de `genHirPatternAt`. Todo
  inteiro vive num slot `i64` no IR, então `u32 x = a << 26` guardava 58
  bits e a comparação seguinte lia lixo. Como o índice de array/list/span
  também é `i64` (não há `sext` — tudo já é `i64`), um `u32` com lixo virava
  offset gigante e causava **heap out-of-bounds**.

  Corrigido com `Irgen::normalizeUInt` + `genHirExpr` como wrapper de
  `genHirExprRaw` (espelha `emitUIntNormalize` do x64). Corrigiu
  `uint_ops` e `static_byte_literals`.

- **Backend LLVM/IR não compilava NENHUM programa** (regressão de `7ee2841`).
  `SBType` ganhou o membro `Int64` e `file_hash` passou a retornar `SBType::Int64`,
  mas os dois `switch` de `irgen.cpp` (retorno e parâmetros) não foram
  atualizados — o tipo de retorno ficava **vazio** e o IR gerado saía
  `declare  @hphl_file_hash(ptr)`, que o LLVM rejeita com
  `error: expected type`. Como a declaração é emitida para todo módulo,
  **qualquer** programa falhava em `--backend llvm` (e em `ir`, `aarch64`,
  `wasm`, que compartilham o `irgen`). O x64 não era afetado — tem caminho
  próprio. **O build `--backend llvm` do ProkionEngine estava quebrado** (o
  `hpproj.json` declara `llvm` em todos os targets).
  Corrigido em `irgen.cpp` com `case SBType::Int64` nos dois `switch`.

- **Crash do compilador em `match` sobre enum rico com valor explícito**
  (acesso fora dos limites). O padrão de `match` guardava a **tag** da
  variante em `constValue`, e o codegen usava esse valor como **índice** do
  vetor `EnumDecl::entries` (indexado por **posição**). Com valores
  explícitos (`enum E { A = 5, B(int x) }`) os dois divergem, e o acesso saía
  do vetor — o compilador crashava com *Heap Out-of-Bounds* em
  `Lowerer::wrapPattern`, em código **válido**. Atinge todos os backends
  (o caminho HIR é compartilhado; só o fallback AST por template evitava).
  O `Pattern` do AST passou a carregar `entryIndex` (a posição) separado da
  tag (`ast.h`, `semantic.cpp`, `hir/hir.cpp`, `codegen/match_pattern.cpp`).

- **Overflow de heap na célula de enum rico no backend IR/LLVM**. A célula era
  alocada com `malloc(i64 16)` fixo, mas cada payload é gravado em
  `8*(i+1)` — uma variante com 2+ payloads escrevia **8 bytes ou mais depois
  do fim** da alocação. E a tag gravada era o **índice** da entrada, não a
  tag: com valores explícitos, o `match` comparava a tag real contra o índice
  e **nunca casava**. Agora a célula é alocada com `8 + 8*n` e a tag correta
  (`entries[index].value`), espelhando o x64.

- **A suíte não rodava os binários dos backends que não são x64**. O bloco
  de execução em `tools/test.ps1` tinha `Backend -eq "x64"` hardcoded, então
  `llvm`/`ir`/`aarch64`/`wasm` só eram verificados por "compilou" — nunca
  executados. O backend LLVM é o do engine, e foi nele que sobreviveram os
  dois bugs acima. Agora o `llvm` (que produz e linka `.exe`) também executa.

- **A suíte `selfhost` era um no-op silencioso**. `Run-Selfhost` procurava
  `tests/selfhost/`, que não existe (os testes estão em `selfhost/tst_*.hphl`),
  imprimia "SKIP" e seguia — o CI ficava verde sem rodar nada. Apontado para
  o diretório certo, filtrando os programas autônomos.

- **O CI não rodava em branch nenhuma**. O trigger apontava para
  `[master, m-sprint3-v092, m-sprint4-v093, m-sprint5-v094]`, branches que
  não existem mais; o repositório está em `dev-v2`. Agora o push roda em
  qualquer branch e o PR em `main`/`dev-v2`.

- **`tools/test.ps1` agora é multiplataforma**. O binário do `build.sh` (Unix)
  não tem extensão `.exe`, e o path era hardcoded para Windows — por isso o
  job Unix do CI só rodava `hello.hphl` à mão. Nova suite `-Suite ci`
  (positive + negative + selfhost + os 5 backends) é a que o CI usa.

- **Novo teste de regressão**: `tests/positive/enum_rich_regress.hphl` cobre
  enum rico com tag explícita e com 3 payloads nos backends que executam.

- **Selfhost Modularization & Parity Milestones**:
  - Selfhost compiler modularized under `selfhost/src/` (`ast/ast.hphl`, `frontend/token.hphl`, `frontend/lexer.hphl`, `frontend/parser.hphl`, `semantic/semantic.hphl`, `codegen/codegen.hphl`, `main.hphl`).
  - Dynamic collections in selfhost with 100% byte-for-byte parity against `hphlc.exe`: `list<T>` (`add`, `len`, `cap`, `list[i] = v`, `foreach`) and native `map<K, V>`.
  - Advanced generics in selfhost with monomorphization: `where T : supports +` constraints (int, float, string concat), generic interfaces with vtable (`generic_interface_full`), generic inheritance and variance.
  - Consolidated bootstrap and E2E tests: `tests/scripts/test_bootstrap.ps1` and `tests/scripts/test_selfhost_e2e.ps1` (5/5 PASS).
- **FFI v2 (`ptr`, `addr_of`, `mem_*`)**:
  - Opaque pointer type `ptr` (void*) for C/Vulkan interop; `addr_of(x)` of lvalues; 17 builtins `mem_alloc/free/peek/poke/copy/fill/zero`.
  - `extern "lib"` forwards `-l<lib>` with `-L` from `HPHL_LIBDIR` and `$VULKAN_SDK/Lib` (single-file CLI, `--project`, and DAP).
- **`match` with string and char patterns**:
  - `"text"` literals (content comparison), `'c'` literals and `'a'..'z'` ranges; string/char subjects require a trailing `'_'`; x64 and LLVM/HIR backends.
- **`ord(s[, i])` / `chr(c)`**, **`mem_zero(dst, n)`** (zeroes with no offset ambiguity).
- **`foreach (x in xs)` without type** (infers from the element, like `var`).
- **`tools/fuzz.ps1`**: frontend/backend fuzzer (corpus mutation, classifies OK/DIAG/CRASH/HANG; 800 clean cases on debut).
- **Contextual `pool`/`base`** as identifiers (`pool T x` policy and `base.M()` calls intact).
- **IDE: Ctrl+Enter compiles `.hpproj`** (searches current/parent folders); tree with data binding (`FileNode`); `.lvl`/shader extensions; folder via CLI.
- **Playable ProkionEngine FPS** validating the ecosystem (menu/waves/boss, 6 Vulkan pipelines, bitmap HUD, SFX, standalone visual editor, `levels/*.lvl`).

- **Bit-Parametrized Primitive Types (`int<N>`, `float<N>`, `char<N>`, `bool<N>`, `string<N>`)**:
  - Parametrization in bits (`<N>`): `int<1>` up to `int<1024>` (default: `int<32>` / 4 bytes), `float<16>` (half), `float<32>` (single), `float<64>` (double), `float<128>` (quad/fp128) up to `float<1024>`, `char<8>` (UTF-8), `char<16>` (UTF-16), `char<32>` (UTF-32), `bool<1>`, `bool<8>`, and `string<N>`.
  - Full end-to-end support in lexer, parser, type checker/coercion, LLVM IR emission, and LSP/IDE autocompletion.
  - Clarified that `uint` is not an HPHL keyword; unsigned types use `u8`, `u16`, `u32`, `u64`.
- **Dynamic JSON Localization Engine (i18n)**:
  - Replaced hardcoded string resources with dynamic JSON localization (`LocalizationManager.cs`).
  - Community translations: loads from `locales/`, `ide/locales/`, and user directory `~/.hphl/locales/` without recompilation.
  - Complete translations for English (`en`), Portuguese (`ptbr`), and Spanish (`es`) with 374 keys each.
  - Full localization across all IDE dialogs: Preferences, New Project, Package Manager, Global Search, Command Palette, Rename Symbol, and Memory Inspector.
- **Package Manager CLI & GUI**:
  - Package manager CLI commands `hphl fetch`, `hphl install`, `hphl build` with lockfile generation (`package.lock`).
  - Dedicated visual Package Manager dialog with search, install, and dependency inspection.
- **Side-by-Side Disassembly Viewer (`Ctrl+K, Ctrl+D`)**:
  - Automatically compiles HPHL code to native x64 assembly (or LLVM IR) and displays it in a side-by-side split editor.
  - Bidirectional line synchronization between HPHL source code and emitted assembly instructions using `# [line N]` metadata.
- **Code Actions & Quick Fixes (`Alt+Enter` / `Ctrl+.`)**:
  - Contextual smart suggestions menu for syntax and semantic diagnostics.
  - Automatically imports missing module dependencies (`import X;`).
  - Suggests explicit type casts for bit-width discrepancies (e.g. `(int<8>)`, `(float<32>)`).
  - Removes unused local variables and parameters.
- **Find All References (`Shift+F12`)**:
  - Integrated bottom panel tab (`TabItemReferences`) displaying all symbol definitions and usages across the workspace.
  - Powered by LSP `textDocument/references` with instant caret jump upon item selection.
- **Visual Profiling & Performance Metrics**:
  - Bottom panel profiling dashboard (`TabItemProfiler`) with metric cards: Total Execution Time, Young Gen GC, Old Gen GC, GC Pauses, Heap Memory / Peak, Allocation Rate.
  - Comprehensive per-function CPU load table with CSV export capabilities.
- **Code Minimap in Editor**:
  - High-performance custom canvas minimap (`MinimapControl.cs`) on the right side of each editor tab.
  - Displays code outline, breakpoint markers, compilation diagnostics, debugger stepping line, and an interactive draggable viewport slider.
  - Toggleable via `Exibir -> Minimapa` menu and saved across sessions in `ide_config.json`.
- **LSP Inlay Hints**:
  - Visual inline badges rendered within AvaloniaEdit displaying resolved types (`: int<32>`) and parameter names without modifying document character positions.
  - Automatically fetched and updated via LSP `textDocument/inlayHint`.
- **Real-Time Signature Help (`Ctrl+Shift+Space` / `(`, `,`)**:
  - Interactive parameter assistant popup showing function signatures and documentation.
  - Dynamically highlights active parameter in yellow as arguments are typed.
- **Profiler Flamegraph & Heap Memory Timeline**:
  - Hierarchical execution visualizer with proportional CPU load blocks and interactive tooltips.
  - Memory timeline chart tracking heap size over time with Young Gen and Old Gen GC event markers and pause durations.
- **Integrated Hex Viewer & Byte Decoder (`TabItemMemory`)**:
  - Bottom panel tab for inspecting arbitrary memory blocks, variable memory layouts, and GC heap dumps in 3 columns (Offset, Hex Bytes, ASCII).
  - Live multi-type byte inspector decoding selected offsets into Int8, Int16, Int32, Int64, Float32, Float64, and 8-bit binary.

### Fixed

- **`match`: identificador de constante no padrão virava binding e casava com tudo.** Um padrão `K_ONE` era sempre tratado como `Bind` (ou, quando qualificado como `Mod.K_ONE`, resolvia para o valor default `0`), então `match (x) { PCP_OK => ... }` nunca comparava e um `match` com constantes nomeadas caía silenciosamente no primeiro braço. O semântico agora coleta os valores compile-time visíveis por escopo (globais e locais, incluindo dobra de constantes anteriores), resolve `Mod.CONST` pelo prefixo de módulo mais longo e converte o padrão para `Const`/`StrConst`; nomes mutáveis continuam sendo bindings (shadowing preservado). Const com valor de runtime vira erro explícito (`constante 'X' não tem valor inteiro conhecido em tempo de compilação`) em vez de binding silencioso. Testes: `tests/positive/match_const.hphl` (13 checks, x64 e LLVM) e `tests/negative/erro_match_const_runtime.hphl`.
- **x64: `args()` voltava vazio porque o prologo do entry point lia `argc`/`argv` de `24(%rbp)`/`32(%rbp)`.** Na ABI Windows x64 o CRT passa os dois em `rcx`/`rdx`; esses offsets de pilha sao o segundo/terceiro argumento de pilha (`16(%rbp)` e' o return address). O caminho HIR ainda chamava `hphl_err_register` antes de `hphl_init_args`, clobberando os dois registradores. Agora o entry usa `rcx`/`rdx` direto e inicializa args antes de qualquer call. Teste: `tests/positive/args_entry.hphl` (exige `argv.Length >= 1` e `argv[0]` nao vazio).
- **x64/llvm: operacoes `u8`/`u16`/`u32` nao eram truncadas para a largura do tipo.** Os dois backends representam inteiros em slots de 64 bits, entao `u32 x = a << 26` guardava ate 58 bits; `x >> n`, comparacoes e impressao liam lixo nos bits altos. O codegen agora normaliza o resultado de toda expressao UInt (`movzbq`/`movzwq`/`movl` no x64; `trunc`+`zext` no LLVM) e antes dos stores de atribuicao/declaracao. No x64 o peephole R1 apagava `movl %eax, %eax` como "self-move", mas essa forma de 32 bits e justamente a zero-extensao que trunca o valor -- R1 agora so remove self-moves de 64 bits (`movq`/`movsd`). Teste: `tests/positive/uint_ops.hphl` (shifts, OR, XOR, wraps de `+=`/`*=`/`-=`, `u8`/`u16`), executado nos dois backends.
- **llvm: express�o `bool` passada direto para um par�metro `bool` de CONSTRUTOR produzia IR inv�lido.** O caminho de chamada comum (`genHirCall`) tinha a coer��o `i1`->`i8`, mas o caminho do construtor (`genHirNew`) n�o: `new Foo(x == 1)` emitia o `i1` da compara��o direto num par�metro `i8` e o LLVM recusava ("defined with type 'i1' but expected 'i8'"). O x64 passava limpinho (o `bool` ocupava um byte), e por isso o bug ficava escondido � s� o llvm quebrava. O gatilho � a compara��o **com um campo** (`this.flag == 1`): uma compara��o literal (`1 == 1`) passava, porque o irgen normaliza a constante para `i8`. A coer��o virou um lugar �nico (`Irgen::coerceBoolArg`), usado pelos dois caminhos, e agora alarga (`zext`) ou estreita (`trunc`) conforme a largura do alvo � um `trunc` para um alvo maior � IR inv�lido ("invalid cast opcode for cast from 'i8' to 'i64'"). Bug real encontrado no ProkionEngine: `new Light(..., false)` e `new PostProcessVolume(x == 1)` quebravam o build llvm do editor, com o x64 passando limpinho. Test: `tests/positive/bool_to_ctor_param.hphl`.
- **Validation-layer debug messenger was never attached — every validation gate was false-green.** With `HPHL_VK_VALIDATION=1` the instance requested `VK_LAYER_KHRONOS_validation` but not `VK_EXT_debug_utils`, so `vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT")` returned NULL; the C shim (`compiler/src/runtime/debug/vkdebug.c`) bailed with "messenger ausente" and the layer dropped every message — a gate that counts "Validation Error" in that stream always passes. Four shim bugs fixed: (1) the vulkan package (`VkContext.hphl`) appends `VK_EXT_debug_utils` to the instance extensions when validation is requested; (2) `VkDebugUtilsMessengerCreateInfoEXT` was 40 bytes with wrong offsets (wrote the mask into `pNext`) — correct 48-byte layout (sType/pNext/flags/severity/type/callback/userData at 0/8/16/20/24/32/40); (3) the callback read `pMessage` at offset 8 (`pNext`) instead of 40; (4) the `vkCreateDebugUtilsMessengerEXT` typedef/call had 3 arguments — missing the out-pointer, so the driver wrote the messenger handle to a garbage pointer (access violation `0xC0000005`). Plus `vk_debug_detach` (Added) for the child-object teardown order. With the layer attached, ProkionEngine's `HybridReflCheck` gate runs with zero "Validation Error" and clean sync validation; its `test.ps1` gained tripwires (fail if the messenger did not attach, or if the validation run crashes with `exit != 0`) and per-check validation logs (parallel workers collided on a single file → spurious `exit=1`).
- **Negative literals in global array initializers were emitted as `0` (x64) or broke IR (LLVM).** Both array-literal collectors (`Codegen::collectArrayValues` in `codegen/expr_ast.cpp`, `Irgen::collectArrayBytes` in `irgen/irgen.cpp`) only handled `IntLit`/`FloatLit`/`BoolLit`/`CharLit`/`StringLit` — a unary `-N` fell into `default: 0`. Scalar globals already handled `Unary Neg/BitNot`; arrays now mirror that (plus negated `FloatLit`). Real-world catch: every embedded SPIR-V word array in ProkionEngine's shader catalog carried exactly one negative (the ray direction `-1.0f`), which zeroed the ray and made all Vulkan ray queries miss with zero validation errors. Test: `tests/positive/array_neg_literal.hphl`.
- **llvm: `bool` expression passed directly to an `int` parameter produced invalid IR.** `genHirCall` extended `i1` to a fixed `i8`, but HPHL `int` params are `i64` (`"'%t24' defined with type 'i8' but expected 'i64'"`). The extension now targets the parameter's LLVM width (`i16`/`i32`/`i64`), covering both `i1` comparisons and `i8` bool values. Test: `tests/positive/bool_to_int_call.hphl`.

- **vulkan: `VkAttachmentDescription.storeOp` was `DONT_CARE` where it needed to be `STORE`.** The four attachment helpers (`VkAllocAttachDesc`, `VkAllocAttachDescFinal`, `VkAllocAttachDepthDesc`, `VkAllocAttachDepthDescFinal`) wrote `1` to `storeOp` (offset 16). That tells the driver the attachment's contents after the render pass are undefined and **may not be stored** — so a pass that clears color with `loadOp = CLEAR` and then discards the result hands tile garbage to the rest of the frame. The symptom in ProkionEngine was a period-8 "reticle" with ~1/8 correct pixels, identical in the offscreen readback and the presented image. `DONT_CARE` is legal, so no validator complains. `stencilLoadOp`/`stencilStoreOp` also went from `LOAD`/`STORE` to `DONT_CARE` (the field is ignored on stencil-less formats, but `LOAD` on a color attachment means nothing). See `docs/render-reticle.md` in ProkionEngine.
- **vulkan: `vkCmdCopyImageToBuffer` with `srcImageLayout = 7`** (that's `TRANSFER_DST_OPTIMAL`, not `TRANSFER_SRC_OPTIMAL`, which is 6). Reading from `DST_OPTIMAL` violates the copy VUID and the driver reads the image with the wrong compression/tiling. Affected the engine's offscreen readback.
- **vulkan: `VkBufferImageCopy` with `bufferImageHeight = 1`**, illegal per spec (must be 0 or ≥ the extent height): with 1 < h, rows y ≥ 1 address outside the buffer image. Now 0/0, tightly packed, the canonical form.
- **llvm: LICM over an indexed `list` in a loop produced a nonexistent local for a global `list`.** The preheader preload of `count`/`items` for `for`/`while` resolved the variable's address with `findLocalSlot`, which is correct for locals but **not** for globals: with no `slotStack_` entry, the fallback is `"%.<name>"` — a local nobody defines. The IR came out as `load ptr, ptr %.g` and LLVM rejected the whole module with `use of undefined value '%.g'`, **with no line number and no hint of which construct**. The trigger is narrow: it requires the **global** list *indexed* inside the loop body (using just `.Length` in the condition doesn't trigger the list preload), and only on the llvm backend — x64 never goes through irgen, which is why the bug survived so long. It was ProkionEngine's `window` package scroll callback, and that's why it blocked validating the renderer on the second backend. The `globalNames_` field existed on the class and **was never populated**; now it is, and a new `listVarAddress()` tells locals apart from globals instead of returning the fallback. Test: `tests/positive/global_list_index_in_loop.hphl` (covers `for` and `while`, plus the list growing after the preload).
- **llvm: global `double`/`float` literal was truncated.** irgen emitted global initializers with `std::to_string(double)`, which is `%g` — 6 significant digits. `float f = 1.0e-7;` became `0` and the program ran with a different value, silently. The initializer now emits the IEEE-754 bits (`0x%016llX` for `double`, `0x%08X` for `float`), which is exact and backend-independent; `float` goes through `double` to avoid literal narrowing. Test: `tests/positive/float_global_literal.hphl`.
- **x64: `list`/`map` field filled in the constructor was discarded.** `genInitClassFields` — which allocates a fresh `list`/`map` for each field of those types — ran AFTER the constructor call, replacing the list the constructor had built. The pointer survived, the `count` didn't: `Length()` read from another method returned 0, silently. It's the skeleton of every pre-allocated store (ProkionEngine's ECS), which is why it escaped small tests. Order fixed on both paths (`expr_ast.cpp` and `expr_hir.cpp`): object → field defaults → constructor. Test: `tests/positive/ctor_list_field.hphl`.
- **x64: call hidden inside a cast broke comparison.** The comparator stages the left operand in `%r10` when it thinks the right side has no call — but `%r10` is volatile in the x64-64 ABI, so `a == (u64)f(x)` compared garbage with no panic. `hirHasCall` didn't look through `Cast` (nor `LoadAt`, `CellTag`, `ArrayLit`, `TupleLit`); `New`/`OptCtor` now count as calls. Test: `tests/positive/call_under_cast_cmp.hphl`.
- **C-style integer division on all divisors**: peephole M13.3 (`sar`/`and` for powers of 2) did floor while `idiv`/`sdiv` truncate (x64 disagreed with LLVM); branchless bias restores truncation with the optimization kept.
- **`linkObjects` (`--project` build)** forwards `-lwsock32 -lbcrypt -lz` like the single-file path (link broke on missing zlib).
- **`test_sat.hphl`** moved to positives: it passed for the wrong reason (used nonexistent `chr`); fixed `saturate` passes by definition.

- **Autocomplete UX**: Fixed bug where typing additional characters during active completion reset the item selection back to index 0. Preserved open completion window and added immediate prefix selection via `cw.CompletionList.SelectItem(currentWord)`.
- **CLI & Loader Localization**: Localized module loader errors and CLI task logs in `loader.cpp` and `message_loader.cpp`.

---

## [v0.94.0] — 2026-09-05 — hotfix: bugs 1.1–1.10

- **1.1 [P0]** `gc_pressure()` no longer causes ACCESS_VIOLATION: the conservative stack scan is now bounded by the thread's real `StackBase` (`NT_TIB` on Windows).
- **1.2/1.10 [P0/P2]** GC no longer loses references in large linked lists (`gc_stress_100k` → `cnt=100000 PASS`): (a) dereferences root slots (`*(void**)rv`), (b) registers class descriptors at the start of `main`, (c) adds promoted objects to the remembered set (old→young).
- **1.3 [P1]** added `Codegen::slotRefMem()` (memory reference) and applied it at all 14 `leaq` sites. Regalloc reactivation **deferred** (needs its own liveness analysis; `cnt++` in a `while` loop breaks).
- **1.4 [P1]** `new list<T>()` and `new map<K,V>()` supported (parser + semantic + HIR/AST codegen).
- **1.5 [P1]** `message_loader` resolves `messages/ptbr.json` relative to the executable (Windows/Linux/macOS).
- **1.6 [P1]** builtins returning integers (e.g. `str_len`, `parse_int`) are now compatible with `int` variables.
- **1.7 [P2]** `new int[N]` (heap array) and `new int(...)`/primitives on the heap supported.
- **1.8 [P2]** string indexing `s[i]` returns `char` (new `hphl_str_char_index` runtime).
- **1.9 [P2]** `??` operator accepts nullable references (class/string/list/map), not just `Option<T>`.

---

## [v0.93.0] — 2026-09-04 — Sprint 4 (Docs + IDE + Compat)

**Theme:** Documentation, IDE polish, runtime ABI stability.

### Highlights

- **Runtime ABI v1.0** is now stable: `HPHL_RUNTIME_ABI_VERSION = 100` (`runtime/runtime.h`). Programs abort on mismatch.
- **Compatibility policy** documented (`docs/COMPAT.md`).
- **Language Reference** complete (`docs/reference/language.md`).
- **Standard Library Reference** auto-generated from `stdbuiltins.cpp` via `tools/gen_stdlib_doc.py`.
- **Tutorial** "HP-HL in 30 minutes" (`docs/tutorial/30min.md`).
- **Migration guide** for C++ and Rust programmers (`docs/migration.md`).
- **Cookbook** with 10 patterns + 5 runnable examples (`docs/cookbook/index.md`).
- **IDE user guide** (`docs/ide.md`).
- **ARCHITECTURE.md** rewritten for v0.93.0 with the 8-subsystem layout.

### Compiler

- COMPAT-2: emit `hphl_runtime_abi_version()` check at program startup; mismatch → abort.
- COMPAT-2: runtime now exports `hphl_runtime_abi_version()` returning `100`.
- COMPAT-2: string `runtime/VERSION` documents the ABI version.

### Documentation

- DOC-1: 5-lesson tutorial (Hello → Classes/Generics → Memory Policies → Concurrency → Project).
- DOC-2: full Language Reference with all keywords and types.
- DOC-3: auto-generated Stdlib Reference (88 builtins across 7 categories).
- DOC-4: migration guide with C++/Rust→HP-HL cheat sheet.
- DOC-5: 50+ examples curated, 5 cookbook examples added.
- DOC-6: IDE user guide with keybindings and screenshots.
- DOC-7: 10 cookbook patterns (RAII, Builder, Visitor, Observer, Iterator, Singleton, Producer/Consumer, Pipeline, Map-Reduce, State Machine).
- ARCH-1: ARCHITECTURE.md rewritten for 8 subsystems.
- ARCH-2: this CHANGELOG.md reorganized.

### Tests

- 210/210 tests passing.

---

## [v0.92.0] — 2026-09-03 — Sprint 3 (Frontend polish + Regalloc + MIR)

**Theme:** Last "deferred" items from M2-M7 closed. Coalescing peephole re-enabled. Async methods in classes work.

### Highlights

- **A2 — generic interfaces** accepted by parser, warning emitted for partial monomorphization.
- **A3 — async methods in classes** fully functional. `this` is loaded from env slot 0 in async methods.
- **C3 — coalescing peephole** re-enabled: `movq A,%rcx; movq %rcx,B` → `movq A,B` (when A is a register).
- Several other small bugfixes.

### Compiler

- A2: parser accepts `I<int>` in interface lists; semantic strips generic args when looking up the interface; warning for partial monomorphization.
- A3: parser propagates `isAsync` flag to `parseFunctionDecl` for methods; semantic marks the call as `isAsyncCall` and wraps return in `task<T>`; codegen loads `this` from env slot 0 and parameters from slot 1+ in async methods.
- C3: `dbg.cpp` coalescing re-enabled with AT&T-aware src/dst parsing.

### Tests

- 210/210 tests passing.

---

## [v0.91.0] — 2026-09-01 — Sprint 2 (Stdlib + Network + Datetime)

**Theme:** Complete the standard library. Add networking and datetime.

22/22 items closed. 203/203 tests passing.

### Compiler

- Stdlib complete: `split`, `trim`, `toUpper`, `toLower`, `format`, JSON get/set, socket/connect/listen/accept, datetime, mutex/condvar wrappers.
- Network: `std.net` module with `socket`, `bind`, `listen`, `accept`, `connect`, `send`, `recv`.
- Datetime: `std.datetime` with `now`, `now_ms`, `format`.
- Concurrency wrappers: `std.sync` with mutex, condvar, semaphore, event, barrier.

### Runtime

- New `runtime/net/` subsystem (BSD sockets wrapper).
- New `runtime/datetime.c` (QPC-based monotonic clock).
- New `runtime/concurrency/condition_variable.c`, `atomic.c` (M_RV1 F11).

### Tests

- 203/203 tests passing.

---

## [v0.90.0] — 2026-09-01 — Sprint 1 (Build system + Concurrency base)

**Theme:** `hphl.pkg.toml` + `hphl` CLI. Worker pool, async, GC improvements.

16/19 items closed.

### Compiler / Tools

- New `hphl.pkg.toml` manifest (TOML, M_RV1 H6): name, version, entry, sources, dependencies, [tasks].
- New `hphl` CLI subcommands: `new`, `install`, `build`, `run`, `test`, `fetch`.
- Semver 2.0 (`parseSemVer` + `compareSemVer` + `resolveVersion`).
- `tools/build.ps1` with auto-detect MSYS2, auto-discover `*.cpp`, `-Debug` flag.
- `tools/clean.ps1` with `-All` flag.

### Runtime

- Worker pool auto-detect (`GetSystemInfo` / `GetActiveProcessorCount`).
- `HPHL_WORKERS`, `HPHL_MAX_TASKS` env overrides + auto-grow.
- Striped locks (64) with `_mm_pause`.
- Hash-based `gc_map_*` O(1) for `unregister`.
- Inline write barrier `bt $32/$36` + fast-path `lock xaddq`.
- In-place promotion `hdr[1] |= HPHL_HDR_GEN_BIT`.

### Tests

- 209/209 tests passing.

---

## [v0.89.0] — 2026-09-01 — M30

**Theme:** GC O(1) finalization. TOML parser. Self-host extras.

- M30: GC O(1) unregister, barrier inline, promotion in-place.
- M30: `hphl.pkg.toml` TOML parser + semver 2.0.
- M30: `tools/build.ps1` without hardcoded MSYS2.
- M30: error caret `line/column + ^`.
- M30: i18n foundation (`en.json`, `ptbr.json`).

---

## [v0.86.x] — 2026-08-30 — M28 (TCO + GC)

- M28: TCO self-tail-call + frame size reduction + 8 MB stack.
- M28: GC precise roots (28.1) + safety suite (28.4).
- M28: GC r10 collapse **disabled** (regressions in `hello`/`batch`).

---

## [v0.55.x — v0.85.x] — M21-M27

- M27: complete stdlib (string, math, file, system, datetime).
- M26: benchmarks, incremental build, build system.
- M25: LSP advanced (completion, inlay hints).
- M24: AArch64 backend native (stub via LLVM).
- M23: self-host (monomorphization, E2E).
- M22: backend + tooling (LLVM SSA, Ed25519, WASM, CI).
- M21: runtime GC + self-host extras.

---

## [v0.20.x — v0.54.x] — M18-M20

- M20: GC final + parser + codegen + self-host + rebuild E2E.
- M19: definitive GC (physical arena + incremental tri-color + Main-only trigger).
- M18: GC generational complete (6 sub-fases).
- M17: package fetch remote real (WinHTTP + SHA-256 + lockfile).

---

## [v0.1.x — v0.17.x] — M1-M16

- M1-M16: lexer, parser, semantic, types, symbol, codegen, llvmapi, irgen, HIR optimizer.

---

[Unreleased]: https://github.com/Lettucevy/hphl/compare/v0.93.0...HEAD
[v0.93.0]: https://github.com/Lettucevy/hphl/compare/v0.92.0...v0.93.0
[v0.92.0]: https://github.com/Lettucevy/hphl/compare/v0.91.0...v0.92.0
[v0.91.0]: https://github.com/Lettucevy/hphl/compare/v0.90.0...v0.91.0
[v0.90.0]: https://github.com/Lettucevy/hphl/compare/v0.89.0...v0.90.0
