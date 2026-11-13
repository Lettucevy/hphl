# Referência da Linguagem HP-HL

Este documento é a especificação canônica da linguagem de programação HP-HL. Cobre palavras-chave, tipos, expressões, instruções e arquitetura semântica.

---

## Sistema de Tipos

O HP-HL distingue tipos por valor (`struct`, tipos primitivos) e tipos por referência (`class`, arrays dinâmicos, strings):

### Tipos Primitivos

| Tipo | Tamanho | Descrição |
| :--- | :--- | :--- |
| `int` | 64 bits | Inteiro com sinal em complemento de dois |
| `uint` | 64 bits | Inteiro sem sinal |
| `float` | 64 bits | Ponto flutuante IEEE 754 de precisão dupla (f64) |
| `bool` | 8 bits | Valor booleano (`true` ou `false`) |
| `char` | 8 bits | Caractere ASCII / byte |
| `string` | Gerenciado | Sequência imutável codificada em UTF-8 |
| `ptr` | 64 bits | Ponteiro bruto para interoperabilidade FFI |

---

## Declaração de Tipos: Structs vs Classes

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
```

Sem valor explícito, os valores incrementam a partir de 0. `derive` é
**prefixo** à declaração (`derive Serializable public enum E { ... }`) e
aceita `Equatable`, `Comparable` e `Serializable`.

> **v2 em andamento.** `E.A` tem tipo `E` (não `int`) e não há conversão
> implícita entre `int` e enum em nenhuma direção; `(int)e` funciona para enum
> simples e `E.FromInt(n)` devolve `Option<E>`. A v2 não tem data nem
> previsão: só é lançada quando o ProkionEngine estiver pronto. A referência
> canônica é [reference/language.md](../reference/language.md) (inglês) e
> [COMPAT.md](../../COMPAT.md); o backlog vivo está em
> [v2-status.md](../v2-status.md).

> **Sintaxe de enum rejeitada na v2.** O que antes era aceito e ignorado
> agora é erro de compilação: tipo base (`enum E : u8`), enums aninhados,
> enums genéricos (`enum Result<T, E>`) e `private`/`protected` em enum de
> nível superior. `internal enum` funciona: é visível só dentro do módulo;
> `public` é o padrão. Para enum genérico, use `Option<T>` / `Result<T, E>`.
> Não há data associada; veja [v2-status.md](../v2-status.md).

---

## Interoperabilidade Nativa FFI

Funções externas de bibliotecas dinâmicas C/C++ são declaradas com a cláusula `extern`:

```hphl
extern "kernel32" int GetTickCount();
extern "user32" int MessageBoxA(int hwnd, string text, string caption, int type);
```
