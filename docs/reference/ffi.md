# FFI v2: Foreign Function Interface & Native Interoperability

**FFI v2 (Foreign Function Interface)** in HP-HL enables direct, high-speed interoperability with C/C++ dynamic libraries (`.dll` on Windows, `.so` on Linux, `.dylib` on macOS) and native operating system APIs with zero marshaling overhead.

---

## 1. Declaring External Functions (`extern`)

The `extern` keyword declares function signatures residing in external shared libraries.

### 1.1 Linking Specific Shared Libraries
```hphl
// Import from Win32 subsystem (user32.dll)
extern "user32" int MessageBoxA(ptr hwnd, string text, string caption, int type);
extern "user32" int GetAsyncKeyState(int vKey);

// Import from Vulkan Core (vulkan-1.dll)
extern "vulkan-1" int vkCreateInstance(ptr pCreateInfo, ptr pAllocator, ptr pInstance);
extern "vulkan-1" ptr vkGetInstanceProcAddr(ptr instance, string name);

// Import from SQLite (sqlite3.dll)
extern "sqlite3" int sqlite3_open(string filename, ptr ppDb);
extern "sqlite3" int sqlite3_close(ptr db);

// Block syntax is supported to group multiple declarations:
extern "msvcrt" {
    int abs(int n);
    double sqrt(double x);
}
```

### 1.2 Standard C Runtime Functions (libc / msvcrt)
When the library specifier is omitted, the symbol is resolved directly from the standard C runtime:

```hphl
extern int puts(string text);
extern double sin(double v);
extern double cos(double v);
```

---

## 2. Pointer Operations (`ptr` and `addr_of`)

HP-HL provides the native `ptr` type for raw 64-bit memory addresses and the `addr_of(...)` unary operator to capture stack or heap variable addresses:

```hphl
[layout(C)]
struct Point {
    int x;
    int y;
}

void PointerExample() {
    Point pt;
    pt.x = 100;
    pt.y = 200;

    // Capture raw stack address of the struct
    ptr address = addr_of(pt);

    print("Memory address: ");
    print(address); print("\n");
}
```

---

## 3. Ghost Handles of Zero Cost (`type Name = handle;`)

In APIs like Vulkan, DirectX, and OpenGL, native objects (such as `VkBuffer`, `VkImage`, `VkCommandBuffer`) are represented by 64-bit integer handles. HP-HL prevents accidental type confusion via compile-time Ghost Handles:

```hphl
type VkBuffer = handle;
type VkImage = handle;

// Type-safe at compile time: passing a VkBuffer where VkImage is expected is a compiler error.
// Zero runtime overhead: emitted as plain 64-bit integers in registers (%rcx, %rdx).
```

---

## 4. Native Memory Built-ins (`mem_*`)

> [!IMPORTANT]
> **FFI & C ABI Guarantees (`1.8.0-dev` — Pre-Release):** Both individual declarations and `extern "lib" { ... }` blocks are supported. Every `struct` uses C layout by default (`isLayoutC = true`). Simple enums (`enum E` or `enum E : <int-type>`), `union`, bitfields, `[[packed]]`/`[[alignas(N)]]`, pass-by-value POD structs (`ABI-001`, register ≤ 8B / `sret` > 8B), C varargs (`...`, `ABI-004`), explicit calling conventions (`[[cdecl]]`, `[[stdcall]]`, `[[fastcall]]`, `[[win64]]`, `[[sysv64]]`), and `callback_bind` trampolines are verified against GCC (`ABI-010`). Rich enums (with payloads) and structs/unions containing GC references remain strictly rejected at compile time. See the complete binary specification in [`abi.md`](abi.md).

For low-level communication, Vulkan uniform buffer filling, binary decoding, and raw FFI buffers, the runtime provides 17 intrinsic memory primitives (with full support for scalar aliases `i8..i64`, `u8..u64`, `f32`, `f64`, `byte`, `usize`, `isize`, and target-aware `c_*` types):

| Category | Function | Signature | Description |
| :--- | :--- | :--- | :--- |
| **Allocation** | `mem_alloc` | `mem_alloc(size: int) -> ptr` | Allocates unmanaged raw memory on the system heap. |
| | `mem_free` | `mem_free(p: ptr) -> void` | Frees unmanaged memory allocated via `mem_alloc`. |
| **Unsigned Int Read** | `mem_peek_u8` | `mem_peek_u8(p: ptr, offset: int) -> uint<8>` | Reads an unsigned 8-bit byte. |
| | `mem_peek_u16` | `mem_peek_u16(p: ptr, offset: int) -> uint<16>` | Reads an unsigned 16-bit integer. |
| | `mem_peek_u32` | `mem_peek_u32(p: ptr, offset: int) -> uint<32>` | Reads an unsigned 32-bit integer. |
| | `mem_peek_u64` | `mem_peek_u64(p: ptr, offset: int) -> uint<64>` | Reads an unsigned 64-bit integer. |
| **Unsigned Int Write**| `mem_poke_u8` | `mem_poke_u8(p: ptr, offset: int, val: uint<8>)` | Writes an unsigned 8-bit byte. |
| | `mem_poke_u16` | `mem_poke_u16(p: ptr, offset: int, val: uint<16>)` | Writes an unsigned 16-bit integer. |
| | `mem_poke_u32` | `mem_poke_u32(p: ptr, offset: int, val: uint<32>)` | Writes an unsigned 32-bit integer. |
| | `mem_poke_u64` | `mem_poke_u64(p: ptr, offset: int, val: uint<64>)` | Writes an unsigned 64-bit integer. |
| **Float Read/Write** | `mem_peek_f32` | `mem_peek_f32(p: ptr, offset: int) -> float` | Reads a 32-bit float (`float` / `float<32>`; future alias `f32`). |
| | `mem_poke_f32` | `mem_poke_f32(p: ptr, offset: int, val: float)` | Writes a 32-bit float. |
| | `mem_peek_f64` | `mem_peek_f64(p: ptr, offset: int) -> double` | Reads a 64-bit double (`double` / `float<64>`; future alias `f64`). |
| | `mem_poke_f64` | `mem_poke_f64(p: ptr, offset: int, val: double)` | Writes a 64-bit double. |
| **Block Operations** | `mem_copy` | `mem_copy(dst: ptr, src: ptr, bytes: int)` | High-throughput memory block copy (`memcpy`). |
| | `mem_fill` | `mem_fill(dst: ptr, byteVal: int, bytes: int)`| Fills buffer with byte value (`memset`). |
| | `mem_zero` | `mem_zero(dst: ptr, bytes: int)` | Zeroes memory buffer with 64-byte SIMD optimization. |
| **Volatile MMIO Operations** | `mem_peek_volatile_u8` | `mem_peek_volatile_u8(p: ptr, offset: int) -> int` | Volatile read of 8-bit hardware register. |
| | `mem_poke_volatile_u8` | `mem_poke_volatile_u8(p: ptr, offset: int, val: int)` | Volatile write of 8-bit hardware register. |
| | `mem_peek_volatile_u16` | `mem_peek_volatile_u16(p: ptr, offset: int) -> int` | Volatile read of 16-bit hardware register. |
| | `mem_poke_volatile_u16` | `mem_poke_volatile_u16(p: ptr, offset: int, val: int)` | Volatile write of 16-bit hardware register. |
| | `mem_peek_volatile_u32` | `mem_peek_volatile_u32(p: ptr, offset: int) -> int` | Volatile read of 32-bit hardware register. |
| | `mem_poke_volatile_u32` | `mem_poke_volatile_u32(p: ptr, offset: int, val: int)` | Volatile write of 32-bit hardware register. |
| | `mem_peek_volatile_u64` | `mem_peek_volatile_u64(p: ptr, offset: int) -> int` | Volatile read of 64-bit hardware register. |
| | `mem_poke_volatile_u64` | `mem_poke_volatile_u64(p: ptr, offset: int, val: int)` | Volatile write of 64-bit hardware register. |
| | `mem_barrier` | `mem_barrier()` | Full hardware CPU memory fence (`__sync_synchronize`). |

### Raw Binary I/O Built-ins
- `read_bytes(path: string, dst: ptr, capacity: int) -> int`: Reads raw binary bytes directly into an unmanaged buffer without truncation at NUL (`\0`) characters. Returns byte count or `-1` on error.
- `file_hash(path: string) -> int`: Computes 64-bit FNV-1a hash over raw file bytes on disk without materializing file memory.

---

## 5. Calling Conventions & ABI Compliance

The native x64 codegen strictly conforms to target platform calling conventions:
- **Windows x64 (Microsoft ABI):**
  - First 4 integer/pointer arguments in `%rcx`, `%rdx`, `%r8`, `%r9`.
  - Floating-point arguments in `%xmm0`, `%xmm1`, `%xmm2`, `%xmm3`.
  - Mandatory 32-byte Shadow Space allocated before every `call`.
  - Return values in `%rax` (integer/pointer) and `%xmm0` (float).
- **Linux/macOS x64 (System V AMD64 ABI):**
  - Arguments passed in `%rdi`, `%rsi`, `%rdx`, `%rcx`, `%r8`, `%r9` and `%xmm0`–`%xmm7`.

This ensures binary compatibility with libraries compiled from C, C++, Rust, Zig, or Assembly without thunking layers.

---

## 6. Advanced C ABI Features (`1.4.0-dev`)

### 6.1 Struct Passing and Returning by Value (`ABI-001`)
C functions often take or return structs by value (e.g. `Point { int x, y; }`, `RECT`, `VkOffset2D`). HP-HL classifies structs by ABI:
- **Structs ≤ 8 bytes:** Passed as scalar integer values in the argument register (`%rcx`, `%rdx`, etc.) and returned directly in `%rax`. The caller transparently wraps returned structs into GC-managed value blocks.
- **Structs > 8 bytes:** Passed by caller copy reference and returned via hidden pointer (`sret`) per standard platform C ABI.
- Structs containing managed GC references (`string`, `list`, `map`, `class`) cannot be passed to `extern` C functions and are rejected at compile time.

```hphl
struct Point {
    int x;
    int y;
}

extern Point make_point(int x, int y);
extern int point_sum(Point p);
```

### 6.2 Variadic Functions (`...`, `ABI-004`)
External C functions with variable arguments (such as `printf`, `snprintf`, `wsprintfA`) can be declared using the `...` token as the final parameter:

```hphl
extern "msvcrt" int printf(string fmt, ...);
extern "msvcrt" int snprintf(ptr buf, usize count, string fmt, ...);

void LogMessage() {
    u8[128] buf;
    snprintf(addr_of(buf[0]), 128, "User #%d: %s (score: %.2f)", 42, "Alex", 98.5);
}
```

Standard C argument promotions are automatically applied: `float` arguments are promoted to `double`, and integers narrower than 32 bits are promoted to `i32`. On Windows x64, floating-point arguments in the first four positions are passed in both XMM registers and the corresponding integer registers to satisfy `va_arg` reading from shadow space.

### 6.3 Calling Convention Attributes (`ABI-008`)
Specific calling conventions can be explicitly annotated on function declarations or `extern` blocks using attributes:

```hphl
[[cdecl]] extern "msvcrt" int abs(int n);
[[stdcall]] extern "user32" int MessageBoxA(ptr hwnd, string text, string caption, int type);
[[win64]] extern "msvcrt" int atoi(string s);

extern "msvcrt" {
    [[fastcall]] int labs(int n);
}
```

Supported attributes:
- `[[cdecl]]`: Standard C calling convention.
- `[[stdcall]]`: Win32 standard call convention (callee cleans stack on 32-bit x86; native ABI on x86-64).
- `[[fastcall]]`: Register-based call convention.
- `[[win64]]` / `[[ms_abi]]`: Microsoft x64 calling convention.
- `[[sysv64]]` / `[[sysv_abi]]`: System V AMD64 calling convention.

### 6.4 Unions (`ABI-002`)
Unions provide overlapping storage where all fields share byte offset `0`, matching native C `union` layout:

```hphl
union DataPacket {
    int i;
    float f;
    fixed u8 bytes[4];
}

void ProcessPacket(DataPacket pkt) {
    print(pkt.i);
    print(pkt.f);
}
```

Rules:
- Total size is equal to the largest field's size aligned to the maximum field alignment.
- Managed types tracked by garbage collection (`string`, `list<T>`, `map<K, V>`, heap classes) are strictly forbidden inside `union`.

### 6.5 Bitfields (`ABI-003`)
Structs support bitfields using the `: <width>` syntax, packed into native C storage units (1, 2, 4, or 8 bytes) matching standard MSVC / GCC layout:

```hphl
[layout(C)]
struct Flags {
    u8 active : 1;
    u8 mode   : 3;
    u8 flags  : 4;
}

[layout(C)]
struct Header {
    u32 version : 4;
    u32 kind    : 8;
    u32 length  : 20;
}
```

Bitfields are loaded with automatic bit-shift, masking, and sign-extension (for signed integer fields), and updated via read-modify-write bitwise operations.

### 6.6 Callbacks com Contexto (`ABI-006`)
C APIs frequently take a function pointer without a userdata parameter, or expect standard C function pointers. The `callback_bind` builtin creates a C-callable function pointer that dispatches to a target function while passing bound userdata:

```hphl
[layout(C)]
struct MyContext {
    int factor;
}

int OnEvent(ptr userdata, int a, int b) {
    int factor = mem_peek_i32(userdata, 0);
    return (a + b) * factor;
}

void Register(MyContext ctx) {
    ptr c_callback = callback_bind(&OnEvent, addr_of(ctx));
    // Pass c_callback to native C API expecting int (*)(int, int)
}
```

### 6.7 Automated C Bindgen via libclang (`ABI-009`)

HP-HL provides an automated binding generator `tools/hphl-bindgen/hphl_bindgen.py` powered by the LLVM Clang AST (`libclang`). It inspects C header files directly and emits complete, type-safe HP-HL bindings:

- Maps C scalar types to contextual HP-HL types (`int`, `u8`, `float`, `double`, `usize`, etc.).
- Converts typedef pointers and structs to opaque handles (`using Name = ptr;`).
- Generates `[layout(C)] struct` with natural field types, `fixed T[N]` inline buffers, and `: <width>` bitfields.
- Generates `union` declarations with overlapping field offsets.
- Emits `extern "lib" { ... }` blocks with exact parameter types, variadic `...` varargs, and detected calling conventions (`[[cdecl]]`, `[[stdcall]]`, `[[fastcall]]`).
- Generates compile-time layout sanity assertions (`static_assert(sizeof(...) == ..., "...")` and `static_assert(offsetof(...) == ..., "...")`) to ensure binary layout consistency between the C compiler and HP-HL.

Example invocation:
```bash
python tools/hphl-bindgen/hphl_bindgen.py --header api.h --lib my_lib --emit-checks -o api.hphl
```

### 6.8 Real Native C ABI Verification (`ABI-010`)

Direct binary-level interoperability is continuously tested against native C libraries compiled with GCC (`tests/native_abi/c_probe.c`):
- Scalar structs (≤ 8 bytes) passed in registers and returned in `RAX`.
- Large structs (> 8 bytes) returned via hidden `sret` pointer in `%rcx` (Microsoft x64) / `RDI` (System V).
- Bitfield packing and bitwise manipulation matching native MSVC / GCC layout.
- Variadic C functions (`c_sum_varargs`) called with proper argument promotions.
- Trampolined callbacks (`callback_bind`) invoked by C functions.
- Regression suite: `tests/positive/abi_c_native_e2e.hphl`.

