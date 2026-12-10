# Referência do FFI v2 Nativo e Interoperabilidade

O subsistema Foreign Function Interface (FFI v2) do HP-HL permite vincular e invocar bibliotecas nativas de C, Win32, POSIX, Vulkan e SQLite diretamente a partir do código HP-HL com **zero marshaling overhead** e custo zero de abstração.

---

## 1. Declaração de Funções Externas (`extern`)

```hphl
module app.native;

// Vinculação com DLLs do sistema ou bibliotecas compartilhadas (.so / .dylib)
extern "user32" int MessageBoxA(ptr hwnd, string text, string caption, int type);
extern "kernel32" int GetTickCount();

// Vulkan Core
extern "vulkan-1" int vkCreateInstance(ptr pCreateInfo, ptr pAllocator, ptr pInstance);
extern "vulkan-1" ptr vkGetInstanceProcAddr(ptr instance, string name);

// SQLite
extern "sqlite3" int sqlite3_open(string filename, ptr ppDb);
```

---

## 2. Tipo `ptr` e Operador `addr_of`

O tipo `ptr` representa um endereço de memória de 64 bits (`void*`). O operador `addr_of` captura o endereço de lvalues (variáveis, campos, structs):

```hphl
[layout(C)]
struct Ponto {
    int x;
    int y;
}

Ponto p;
p.x = 10;
p.y = 20;

ptr end = addr_of(p);
```

---

## 3. Ghost Handles de Custo Zero (`type Name = handle;`)

Garante type safety em tempo de compilação para identificadores nativos de 64 bits (como `VkBuffer`, `VkImage`, descritores de arquivo) sem qualquer sobrecusto em tempo de execução:

```hphl
type VkBuffer = handle;
type VkImage = handle;
```

---

## 4. Primitivas Nativas de Memória (`mem_*`)

O runtime disponibiliza 17 built-ins de memória ultra-otimizados:

- **Alocação / Desalocação:** `mem_alloc(bytes) -> ptr`, `mem_free(p: ptr)`
- **Leitura Inteira:** `mem_peek_u8`, `mem_peek_u16`, `mem_peek_u32`, `mem_peek_u64` (retornam larguras `uint<8>`..`uint<64>` / `int`)
- **Escrita Inteira:** `mem_poke_u8`, `mem_poke_u16`, `mem_poke_u32`, `mem_poke_u64`
- **Ponto Flutuante:** `mem_peek_f32` / `mem_poke_f32` (`float`, 32 bits, alias `f32`), `mem_peek_f64` / `mem_poke_f64` (`double`, 64 bits, alias `f64`) — suporte nativo a aliases contextuais `i8..i64`, `u8..u64`, `byte`, `usize`, `isize` e tipos `c_*`.

> [!IMPORTANT]
> **Garantias FFI & ABI C (`1.8.0-dev` — Pré-Release):** Todas as structs usam layout C por padrão (`isLayoutC = true`). Enums simples (`enum E` ou `enum E : <tipo-base>`), `union`, bitfields, `[[packed]]`/`[[alignas(N)]]`, structs POD por valor (`ABI-001`, registrador ≤ 8B / `sret` > 8B), varargs C (`...`), convenções de chamada explícitas (`[[cdecl]]`, `[[stdcall]]`, `[[fastcall]]`, `[[win64]]`, `[[sysv64]]`) e `callback_bind` são suportados e validados contra GCC (`ABI-010`). Enums ricos (com payload) e structs/unions contendo referências GC continuam estritamente rejeitados em fronteiras C. Consulte a especificação binária completa em [`reference_abi.md`](reference_abi.md) e [`../reference/ffi.md`](../reference/ffi.md).
- **Blocos:** `mem_copy(dst, src, bytes)`, `mem_fill(dst, byteVal, bytes)`, `mem_zero(dst, bytes)`
- **E/S Binária Bruta:** `read_bytes(path, dst, cap) -> int` (sem truncamento por caractere NUL) e `file_hash(path) -> int` (hashing FNV-1a 64 em streaming).
