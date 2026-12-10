# ABI Nativa, Layout de Memória & Garantias Binárias (`1.8.0-dev`)

**ID do Documento:** `HPHL-REF-ABI-1.8-PT`  
**Versão Aplicável:** `1.8.0-dev` (Pre-Release) · **Versão da ABI do Runtime:** `200`

> [!WARNING]
> **AVISO DE ABI PRÉ-RELEASE (`ABI 200`):** A ABI de runtime `200` está ativa na `1.8.0-dev` e é incompatível com a `1.0.0` (`ABI 100`). Embora as regras de interoperabilidade C abaixo sejam verificadas contra binários reais do GCC (`ABI-010`), as estruturas internas da ABI `200` **não estão congeladas** até a `2.0.0`.

---

## 1. Handshake da ABI `200` e Cabeçalho de Objeto GC

Todo executável HP-HL compilado embute a constante esperada de ABI do runtime (`HPHL_RUNTIME_ABI_VERSION = 200`, definida em [`compiler/src/runtime/runtime.h`](../../compiler/src/runtime/runtime.h) e [`runtime/VERSION`](../../runtime/VERSION)).

- **Verificação na Inicialização:** Ao iniciar, o runtime valida a versão de ABI do binário compilado contra a `libhphl_rt.a` linkada. Qualquer divergência dispara abort imediato com diagnóstico para evitar corrupção silenciosa de heap.
- **Header GC Enxuto de 8 Bytes (`ABI 200`):**
  - A `1.0.0` (`ABI 100`) usava header de 16 bytes (`[rc][hdr]`, `classId` de 10 bits, máx. 1.023 classes).
  - A `1.8.0-dev` (`ABI 200`) utiliza um único **header de 8 bytes (`uint64_t hdr`)** codificando um **`classId` de 20 bits** (até **1.048.575 classes distintas**), bits de geração/idade, bits de marcação, flags de remembered-set e o bit determinístico `HPHL_HDR_NOSCAN_BIT` (evitando varredura de ponteiros em buffers escalares/POD).

---

## 2. Tabela Canônica de Tamanhos Escalares & Mapeamento C ABI

No HP-HL `1.8.0-dev`, `<N>` em tipos paramétricos (`int<N>`, `uint<N>`, `float<N>`) é **sempre expresso em bits**, nunca em bytes.

| Tipo HP-HL | Aliases Contextuais | Tamanho em Memória | Alinhamento | Equivalente C (Win64 / SysV x64) | Observações |
| :--- | :--- | :---: | :---: | :--- | :--- |
| `bool` | — | 1 B | 1 B | `_Bool` / `uint8_t` | `0` ou `1` |
| `char` | — | 1 B | 1 B | `uint8_t` (`unsigned char`) | **Sempre unsigned** (`0..255`), zero-extended (`movzbl`/`zext`) |
| `int<8>` | `i8`, `sbyte` | 1 B | 1 B | `int8_t` | Inteiro 8 bits com sinal |
| `uint<8>` | `u8`, `byte` | 1 B | 1 B | `uint8_t` | Inteiro 8 bits sem sinal |
| `int<16>` | `i16`, `short` | 2 B | 2 B | `int16_t` | Inteiro 16 bits com sinal |
| `uint<16>` | `u16`, `ushort` | 2 B | 2 B | `uint16_t` | Inteiro 16 bits sem sinal |
| `int` / `int<32>` | `i32` | **4 B** | **4 B** | `int32_t` | `int` padrão ocupa 4 bytes em memória e structs C |
| `uint` / `uint<32>` | `u32` | 4 B | 4 B | `uint32_t` | Inteiro 32 bits sem sinal |
| `long` / `int<64>` | `i64` | 8 B | 8 B | `int64_t` | Inteiro 64 bits com sinal |
| `ulong` / `uint<64>` | `u64` | 8 B | 8 B | `uint64_t` | Inteiro 64 bits sem sinal |
| `float` / `float<32>` | `f32` | **4 B** | **4 B** | `float` | IEEE 754 binary32 (literais: `3.14f`) |
| `double` / `float<64>` | `f64` | **8 B** | **8 B** | `double` | IEEE 754 binary64 (literais: `3.14d`) |
| `isize` / `usize` | — | 8 B (64-bit) / 4 B (`wasm32`) | Alinh. ptr | `intptr_t` / `size_t` | Largura de ponteiro do alvo |
| `ptr` / `T*` | — | 8 B (64-bit) / 4 B (`wasm32`) | Alinh. ptr | `void*` / `T*` | Ponteiro bruto opaco/tipado |
| `enum E` (simples) | `enum E : <base>` | 4 B (padrão) ou `sizeof(base)` | Alinh. base | `int32_t` ou `<base>` | Aceito em FFI `extern` |
| `enum E` (rico) | — | Tag + maior payload unboxed (ou handle 8 B) | Alinh. máx. | **Proibido em FFI** | Erro de compilação em `extern` |

### Aliases C Sensíveis ao Alvo (`--target`)

O compilador disponibiliza aliases built-in resolvidos conforme o alvo de compilação:

- `c_char`, `c_uchar`, `c_short`, `c_ushort`, `c_int`, `c_uint`, `c_long`, `c_ulong`, `c_longlong`, `c_ulonglong`
- `c_size_t`, `c_ssize_t`, `c_ptrdiff_t`, `c_intptr_t`, `c_uintptr_t`, `c_float`, `c_double`, `c_wchar_t`

> [!NOTE]
> **Diferença de largura em `c_long`:** No Windows x64 (LLP64), `c_long` ocupa **4 bytes** (`i32`). Em Linux/macOS x64 e AArch64 (LP64), `c_long` ocupa **8 bytes** (`i64`). Use sempre `c_long` (não `long`) ao mapear headers C que declarem `long`.

---

## 3. Regras de Layout de Agregados (`struct`, `union`, Bitfields)

### 3.1 `struct` (Layout C por Padrão)

A partir da v2 (`1.8.0-dev`), **toda `struct` usa layout C padrão**:
- Campos são dispostos na ordem de declaração com padding para o alinhamento natural de cada membro.
- `sizeof(S)` é arredondado para múltiplo de `alignof(S)` (maior alinhamento entre os campos).
- Se uma `struct` contiver referências gerenciadas pelo GC (`string`, `class`, `list<T>`), ela continua válida internamente no HP-HL (o GC rastreia esses campos recursivamente), mas é **estritamente rejeitada** em fronteiras `extern` C.
- Instâncias de `class` permanecem objetos gerenciados no heap com header `ABI 200` de 8 bytes e nunca são compatíveis com layout C.

### 3.2 Modificadores de Layout & Introspecção em Compilação

| Construção | Semântica |
| :--- | :--- |
| `[[packed]] struct S { ... }` | Define alinhamento de todos os campos para `1` byte sem padding interno ou final (`sizeof(S)` = soma exata dos membros). |
| `[[alignas(N)]] struct S { ... }` | Força alinhamento mínimo potência de 2 (`N >= alignof` natural). |
| `union U { ... }` | União compatível com C: todo membro inicia em `offsetof(U, m) == 0`; `sizeof(U)` = maior campo arredondado ao maior alinhamento. **Campos GC são proibidos** em `union`. |
| `<tipo-int> campo : <largura>;` | Bitfield estilo C empacotado consecutivamente em unidades de 1, 2, 4 ou 8 bytes; bitfields signed fazem extensão de sinal na leitura. |
| `sizeof(T)` / `alignof(T)` / `offsetof(S, f)` | Constantes de compilação válidas para primitivos, enums, structs, unions e arrays fixos; combináveis com `static_assert(...)`. |

### 3.3 Stride de Memória em Coleções e `Span<T>`

- **`list<T>` e `Span<T>` (Escalares e Enums Simples):** Armazenam elementos compactados na **largura C nativa** (`4B` para `int`/`f32`, `2B` para `i16`, `1B` para `u8`/`char`/`bool`, largura base para enums simples) com `HPHL_HDR_NOSCAN_BIT` ativo, eliminando varredura do GC.
- **`list<PodStruct>` e `Span<PodStruct>`:** Armazenamento contíguo em layout C com fatiamento zero-copy via `Span<PodStruct>`.
- **Guarda de Segurança:** Tentar `list<Struct>.Slice` ou `Span<Struct> = list<Struct>` quando o stride do elemento não corresponde ao layout C é **erro de compilação** (previne acessos desalinhados).

---

## 4. Convenções de Chamada C & Passagem FFI

### 4.1 Classificação de Struct por Valor (`ABI-001`)

Ao passar ou retornar uma `struct S` POD por valor em função `extern`:

| `sizeof(S)` | Passagem de Parâmetro | Valor de Retorno |
| :--- | :--- | :--- |
| **1, 2, 4 ou 8 bytes** | Passada em registrador inteiro único (`RCX`/`RDX`/`R8`/`R9` no Win64; `RDI`/`RSI`/… no SysV) | Retornada diretamente em `RAX` |
| **> 8 bytes** (ou tamanhos não-potência de 2 como 3, 5, 6, 7 B no Win64) | Passada via ponteiro oculto para cópia no chamador | Retornada via ponteiro oculto `sret` no primeiro registrador de argumento (`RCX` no Win64 / `RDI` no SysV) |

### 4.2 Funções C Variádicas (`...`) (`ABI-004`)

- Declaradas com `...` como último parâmetro apenas em funções `extern` (proibidas em funções HP-HL nativas).
- **Promoções Padrão da Linguagem C:** `float` (`f32`) é promovido automaticamente para `double` (`f64`); inteiros menores que 32 bits (`i8`, `u8`, `i16`, `u16`, `bool`, `char`) são promovidos para `i32`.
- **Regra de Shadow Registers Win64:** Argumentos variádicos de ponto flutuante nos 4 primeiros slots são espelhados tanto em `XMM0..3` quanto nos registradores inteiros correspondentes (`RCX`, `RDX`, `R8`, `R9`), conforme exigido pela ABI Microsoft x64.

### 4.3 Convenções de Chamada Explícitas (`ABI-008`)

Atributos suportados em funções e blocos `extern`:
- `[[cdecl]]` — Convenção C padrão (`ccc`)
- `[[stdcall]]` — Limpeza pelo callee Win32 (`x86_stdcallcc`)
- `[[fastcall]]` — Passagem rápida por registradores (`x86_fastcallcc`)
- `[[win64]]` / `[[ms_abi]]` — ABI Microsoft x64 (`win64cc`)
- `[[sysv64]]` / `[[sysv_abi]]` — ABI System V AMD64 (`x86_64_sysvcc`)

### 4.4 Callbacks com Contexto (`callback_bind`) (`ABI-006`)

`callback_bind(&fn, userdata)` vincula um ponteiro de contexto a um ponteiro de função C através de um trampoline pré-compilado do runtime, injetando `userdata` como primeiro argumento sem necessidade de estado global mutável.

---

## 5. Proibições Rígidas de FFI em Tempo de Compilação

> [!CAUTION]
> O compilador **rejeita estritamente** as construções abaixo em fronteiras `extern` para garantir integridade de memória e conformidade de ABI:
> 1. **Referências gerenciadas pelo GC dentro de structs ou unions `extern`** (`string`, `class`, `list<T>`, `map<K, V>`, `set<T>`, `channel<T>`).
> 2. **Enums ricos (com payload)** como parâmetros, retornos ou campos de struct `extern`.
> 3. **Funções variádicas (`...`) fora de declarações `extern`**.
> 4. **Narrowing inteiro implícito** em chamadas FFI sem cast explícito.

Todas as regras de ABI acima são validadas continuamente contra uma biblioteca C compartilhada compilada com GCC em `tests/native_abi/c_probe.c` (`tests/positive/abi_c_native_e2e.hphl`).
