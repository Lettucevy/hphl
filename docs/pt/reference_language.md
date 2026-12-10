# Referência da Linguagem HP-HL (`1.8.0-dev` Pre-Release)

> [!WARNING]
> **PRÉ-LANÇAMENTO EXPERIMENTAL (`1.8.0-dev`) — NÃO PRONTO PARA PRODUÇÃO.**
> A especificação da linguagem está em evolução ativa rumo à `2.0.0`. Para garantias binárias e layout C consulte [`reference_abi.md`](reference_abi.md); para flags da CLI consulte [`reference_cli.md`](reference_cli.md); para arquitetura e paridade de backends consulte [`reference_architecture.md`](reference_architecture.md).

Este documento é a especificação canônica em português da linguagem de programação HP-HL. Cobre palavras-chave, tipos, expressões, instruções e arquitetura semântica.

---

## Sistema de Tipos

O HP-HL distingue tipos por valor (`struct`, tipos primitivos) e tipos por referência (`class`, arrays dinâmicos, strings):

### Tipos Primitivos

| Tipo | Tamanho | Descrição |
| :--- | :--- | :--- |
| `int` | 32 bits (`4B`) | Inteiro com sinal (`int<32>`); 4B na memória em structs e layout C |
| `uint` / `uint<N>` | N bits | Inteiro sem sinal parametrizável (`uint<8>`, `uint<16>`, `uint<32>`, `uint<64>`) |
| `float` | 32 bits (`4B`) | Ponto flutuante IEEE 754 precisão simples (`float<32>`, alias `f32`) |
| `double` | 64 bits (`8B`) | Ponto flutuante IEEE 754 precisão dupla (`float<64>`, alias `f64`) |
| `bool` | 8 bits (`1B`) | Valor booleano (`true` ou `false`) |
| `char` | 8 bits (`1B`) | Caractere sem sinal `0..255` (`char<8>`) |
| `string` | Gerenciado | Sequência imutável codificada em UTF-8 |
| `ptr` | 64 bits | Ponteiro bruto para interoperabilidade FFI (32 bits no `wasm32`) |

### Aliases Escalares Contextuais Built-in

O compilador suporta aliases escalares integrados contextuais (`LANG-004`, `LANG-007`, `LANG-012`):
- Inteiros assinados: `i8`, `i16`, `i32`, `i64` (`int<8>` .. `int<64>`).
- Inteiros sem sinal: `u8`, `u16`, `u32`, `u64` (`uint<8>` .. `uint<64>`), e `byte` (`uint<8>`).
- Ponto flutuante: `f32` (`float<32>`), `f64` (`float<64>`).
- Ponteiros nativos do alvo: `usize`, `isize` (64 bits em x64/arm64, 32 bits em wasm32).
- Tipos de interop C target-aware: `c_char`, `c_short`, `c_int`, `c_long`, `c_longlong`, `c_uchar`, `c_ushort`, `c_uint`, `c_ulong`, `c_ulonglong`, `c_size_t`, `c_ssize_t`, `c_ptrdiff_t`, `c_intptr_t`, `c_uintptr_t`, `c_float`, `c_double`, `c_wchar_t`.

---

## Declaração de Tipos: Structs vs Classes

- **`struct`**: Tipo por valor alocado na pilha ou embutido diretamente dentro de outras estruturas. **Toda `struct` utiliza layout C por padrão** (`isLayoutC = true`), com alinhamento e tamanhos naturais C (`int`/`float` 4B, `char`/`bool` 1B, `double`/ponteiros 8B). O atributo `[layout(C)]` é aceito por compatibilidade e é redundante em `struct`. Se a struct contiver referências gerenciadas (`string`, `class`, `list`), o GC varre recursivamente esses campos.
- **`union` (`ABI-002`)**: Tipo por valor com sobreposição de memória onde todos os campos iniciam no offset 0. O tamanho corresponde ao maior campo alinhado ao maior alinhamento. Tipos gerenciados por GC são proibidos em uniões.
- **Bitfields (`ABI-003`)**: Campos de struct podem especificar largura de bits com `: <width>`, empacotados em unidades nativas C (1, 2, 4 ou 8 bytes).
- **Buffers Fixos (`DOC-004`)**: Structs e uniões suportam arrays fixos embutidos com `fixed T nome[N];`, alocando `N * sizeof(T)` bytes contíguos inline sem ponteiros nem heap, equivalente aos membros de array em C (`uint8_t buffer[64];`).
- **`class`**: Tipo por referência gerenciado no heap pelo GC com suporte a herança e despacho virtual. Cada variável de classe armazena um ponteiro de 8 bytes para o objeto.

### Coleções e Fatiamento (`list<T>` e `Span<T>`) (`LANG-009`, `LANG-014`, `LANG-017`)

- **`list<T>`**: Array dinâmico redimensionável no heap. Para tipos escalares (`int`, `float`, `i16`, `u8`, etc.), os elementos são armazenados com a largura nativa C (`typeSizeC`), e o buffer interno é marcado com `HPHL_HDR_NOSCAN_BIT`, isentando-o de varredura pelo GC. Para tipos de referência (`string`, `class`), os elementos ocupam 8 bytes e são rastreados.
- **`Span<T>`**: Visão contígua e sem cópia (ponteiro + comprimento). O passo (*stride*) entre elementos é exatamente `typeSizeC(T)` (4B para `int`/`f32`, 2B para `i16`, 1B para `u8`/`char`/`bool`). Permite fatiamento com `.Slice(offset, count)` sobre arrays fixos, listas e buffers brutos. Fatiamento de `list<Struct>` não é permitido pois elementos em lista de struct são boxed (handles de 8B).

### Operadores de Layout em Tempo de Compilação (`LANG-011`)

O HP-HL disponibiliza operadores intrínsecos avaliados em tempo de compilação:
- `sizeof(T)`: Devolve o tamanho em bytes do tipo `T` (primitivos, enums, structs e arrays fixos).
- `alignof(T)`: Devolve o alinhamento exigido em bytes do tipo `T`.
- `offsetof(T, campo)`: Devolve o deslocamento em bytes do campo dentro da struct `T`.

```hphl
// Struct alocada por valor sem rastreamento de GC
struct Point3D {
    float x;
    float y;
    float z;
}

// Classe gerenciada pelo Coletor de Lixo com suporte a herança
class Actor {
    public string Name;
    public Point3D Position;

    public Actor(string name, Point3D pos) {
        this.Name = name;
        this.Position = pos;
    }

    public virtual void Update(float deltaTime) {
        // Lógica de atualização
    }
}
```

---

## Controle de Fluxo

O HP-HL suporta estruturas familiares de controle:
- `if`, `else if`, `else`
- `while`, `do ... while`
- `for (init; cond; step)`
- `foreach (var item in collection)`
- `switch`, `case`, `default`
- `break`, `continue`, `return`

### `match` — Casamento de Padrões

O `match` é o construtor de despacho por valor do HP-HL. Ele funciona
como expressão (o valor do braço) ou como instrução (bloco no braço):

```hphl
string Estado(int s) {
    return match (s) {
        0 => "zero",
        1 => "one",
        n when n > 0 => "positivo",
        _ => "outro"
    };
}

match (estado) {
    Conectado(ping) => { print(ping); }
    _ => { print("desconectado"); }
}
```

**Padrões disponíveis:**

| Padrão | Exemplo | Nota |
|---|---|---|
| Seletor | `_` | Casa com qualquer valor |
| Constante | `5`, `'A'`, `"texto"` | `string` compara por **conteúdo** |
| Variante | `Conexao(ping, host)` | Enum com payload, `Option`, `Result` |
| Faixa | `1..25` | Só literais; **inclusiva** nas duas pontas |
| Ligação | `x` | Liga o valor |
| Ligação do sujeito | `nome @ padrao` | O nome vem **antes** do padrão |
| Lista | `[a, b, ..resto]` | `..resto` exige nome |
| Struct | `Posicao(x: 0, y: _)` | Nome de campo **obrigatório** |

**Guardas:** a palavra é `when` (não `if`), e a guarda tem de ser `bool`.
Se ela for falsa, o próximo braço é testado.

**Exaustividade:** o compilador **verifica** que o `match` cobre todos os
casos. Para um `enum`, todas as variantes precisam estar cobertas (ou há um
`_`). Para `int`, `char` e `string`, um `_` final é **obrigatório**. Para
`list`, é preciso `_`, `[..resto]`, ou `[]` mais um braço `..resto`.

Se nenhum braço casar em runtime, o programa entra em panic.

> Uma guarda que pode falhar **não satisfaz** a exaustividade: um braço
> `A when cond => ...` conta como cobertura de `A`, mas `A` pode não casar
> — nesse caso o programa entra em panic em runtime. Prefira `when` só
> quando houver um `_` de reserva.

### Enums

```hphl
enum Cor {
    Vermelho = 0,
    Verde = 1,
    Azul = 2
}

enum Rede {
    Desconectado,
    Conectando(string endereco),
    Conectado(int ping, string host)
}
// Enum com tipo base explícito (LANG-006, ABI-005)
enum Status : u8 {
    Ok = 0,
    Warn = 1,
    Fail = 255
}
```

Sem valor explícito, os valores incrementam a partir de 0. Enums simples utilizam representação padrão de 4 bytes (`i32`), ou a largura do tipo base especificado (`u8`, `i16`, `i32`, `i64`, `byte`, etc.), e são aceitos como parâmetros e retornos em funções `extern` FFI. Enums ricos (com payload) são sum types gerenciados no heap (ponteiro de 8B) e são rejeitados no FFI C.

`derive` é **prefixo** ou **posfixo** à declaração (`derive Equatable enum E { ... }` ou `enum E derive Equatable { ... }`) e aceita `Equatable`, `Comparable` e `Serializable`.

> **v2 em andamento.** `E.A` tem tipo `E` (não `int`) e não há conversão
> implícita entre `int` e enum em nenhuma direção; `(int)e` funciona para enum
> simples e `E.FromInt(n)` devolve `Option<E>`. A v2 não tem data nem
> previsão: só é lançada quando o ProkionEngine estiver pronto. A referência
> canônica é [reference/language.md](../reference/language.md) (inglês) e
> [COMPAT.md](../../COMPAT.md); o backlog vivo está em
> [v2-status.md](../v2-status.md).

> **Sintaxe de enum na v2:** enums aninhados, enums genéricos (`enum Result<T, E>`) e `private`/`protected` em enum de nível superior continuam proibidos com erro claro de compilação. `internal enum` funciona: é visível só dentro do módulo; `public` é o padrão. Para enum genérico com payload, use `Option<T>` / `Result<T, E>`. Não há data associada; veja [v2-status.md](../v2-status.md).

---

## Interoperabilidade Nativa FFI

Funções externas de bibliotecas dinâmicas C/C++ são declaradas com a cláusula `extern`:

```hphl
extern "kernel32" int GetTickCount();
extern "user32" int MessageBoxA(ptr hwnd, string text, string caption, int type);
```
