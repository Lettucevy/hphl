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

For low-level communication, Vulkan uniform buffer filling, binary decoding, and raw FFI buffers, the runtime provides 17 intrinsic memory primitives:

| Category | Function | Signature | Description |
| :--- | :--- | :--- | :--- |
| **Allocation** | `mem_alloc` | `mem_alloc(size: int) -> ptr` | Allocates unmanaged raw memory on the system heap. |
| | `mem_free` | `mem_free(p: ptr) -> void` | Frees unmanaged memory allocated via `mem_alloc`. |
| **Unsigned Int Read** | `mem_peek_u8` | `mem_peek_u8(p: ptr, offset: int) -> u8` | Reads an unsigned 8-bit byte. |
| | `mem_peek_u16` | `mem_peek_u16(p: ptr, offset: int) -> u16` | Reads an unsigned 16-bit integer. |
| | `mem_peek_u32` | `mem_peek_u32(p: ptr, offset: int) -> u32` | Reads an unsigned 32-bit integer. |
| | `mem_peek_u64` | `mem_peek_u64(p: ptr, offset: int) -> u64` | Reads an unsigned 64-bit integer. |
| **Unsigned Int Write**| `mem_poke_u8` | `mem_poke_u8(p: ptr, offset: int, val: u8)` | Writes an unsigned 8-bit byte. |
| | `mem_poke_u16` | `mem_poke_u16(p: ptr, offset: int, val: u16)` | Writes an unsigned 16-bit integer. |
| | `mem_poke_u32` | `mem_poke_u32(p: ptr, offset: int, val: u32)` | Writes an unsigned 32-bit integer. |
| | `mem_poke_u64` | `mem_poke_u64(p: ptr, offset: int, val: u64)` | Writes an unsigned 64-bit integer. |
| **Float Read/Write** | `mem_peek_f32` | `mem_peek_f32(p: ptr, offset: int) -> f32` | Reads a 32-bit float (`float<32>`). |
| | `mem_poke_f32` | `mem_poke_f32(p: ptr, offset: int, val: f32)` | Writes a 32-bit float. |
| | `mem_peek_f64` | `mem_peek_f64(p: ptr, offset: int) -> f64` | Reads a 64-bit double (`float<64>`). |
| | `mem_poke_f64` | `mem_poke_f64(p: ptr, offset: int, val: f64)` | Writes a 64-bit double. |
| **Block Operations** | `mem_copy` | `mem_copy(dst: ptr, src: ptr, bytes: int)` | High-throughput memory block copy (`memcpy`). |
| | `mem_fill` | `mem_fill(dst: ptr, byteVal: int, bytes: int)`| Fills buffer with byte value (`memset`). |
| | `mem_zero` | `mem_zero(dst: ptr, bytes: int)` | Zeroes memory buffer with 64-byte SIMD optimization. |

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
