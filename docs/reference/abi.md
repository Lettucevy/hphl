# Native ABI, Data Layout & Binary Guarantees (`1.8.0-dev`)

**Document ID:** `HPHL-REF-ABI-1.8`  
**Applicable Version:** `1.8.0-dev` (Pre-Release) · **Runtime ABI Version:** `200`

> [!WARNING]
> **PRE-RELEASE ABI NOTICE (`ABI 200`):** Runtime ABI `200` is active in `1.8.0-dev` and incompatible with `1.0.0` (`ABI 100`). While the C-interoperability layout rules below are verified against real GCC binaries (`ABI-010`), internal runtime ABI `200` structures are **not frozen** until `2.0.0`.

---

## 1. Runtime ABI `200` Handshake & Object Header

Every compiled HP-HL executable embeds the expected runtime ABI constant (`HPHL_RUNTIME_ABI_VERSION = 200`, defined in [`compiler/src/runtime/runtime.h`](../../compiler/src/runtime/runtime.h) and [`runtime/VERSION`](../../runtime/VERSION)).

- **Startup Verification:** On startup, the runtime validates the compiled binary's ABI version against the linked `libhphl_rt.a`. A mismatch triggers an immediate diagnostic abort to prevent silent heap corruption.
- **Lean 8-Byte GC Object Header (`ABI 200`):**
  - `1.0.0` (`ABI 100`) used a 16-byte header (`[rc][hdr]`, 10-bit `classId`, max 1,023 classes).
  - `1.8.0-dev` (`ABI 200`) uses a single **8-byte header (`uint64_t hdr`)** encoding a **20-bit `classId`** (supporting up to **1,048,575 distinct classes**), generation/age bits, mark bits, remembered-set flags, and the deterministic `HPHL_HDR_NOSCAN_BIT` (skipping pointer scanning for scalar/POD buffers).

---

## 2. Canonical Scalar Type Sizes & C ABI Mapping

In HP-HL `1.8.0-dev`, `<N>` in parametric types (`int<N>`, `uint<N>`, `float<N>`) is **always measured in bits**, never bytes.

| HP-HL Type | Contextual Aliases | Memory Size | Alignment | C Equivalent (Win64 / SysV x64) | Notes |
| :--- | :--- | :---: | :---: | :--- | :--- |
| `bool` | — | 1 B | 1 B | `_Bool` / `uint8_t` | `0` or `1` |
| `char` | — | 1 B | 1 B | `uint8_t` (`unsigned char`) | **Always unsigned** (`0..255`), zero-extended (`movzbl`/`zext`) |
| `int<8>` | `i8`, `sbyte` | 1 B | 1 B | `int8_t` | Signed 8-bit |
| `uint<8>` | `u8`, `byte` | 1 B | 1 B | `uint8_t` | Unsigned 8-bit |
| `int<16>` | `i16`, `short` | 2 B | 2 B | `int16_t` | Signed 16-bit |
| `uint<16>` | `u16`, `ushort` | 2 B | 2 B | `uint16_t` | Unsigned 16-bit |
| `int` / `int<32>` | `i32` | **4 B** | **4 B** | `int32_t` | Default `int` is 32-bit in memory & C structs |
| `uint` / `uint<32>` | `u32` | 4 B | 4 B | `uint32_t` | Unsigned 32-bit |
| `long` / `int<64>` | `i64` | 8 B | 8 B | `int64_t` | Signed 64-bit |
| `ulong` / `uint<64>` | `u64` | 8 B | 8 B | `uint64_t` | Unsigned 64-bit |
| `float` / `float<32>` | `f32` | **4 B** | **4 B** | `float` | IEEE 754 binary32 (literals: `3.14f`) |
| `double` / `float<64>` | `f64` | **8 B** | **8 B** | `double` | IEEE 754 binary64 (literals: `3.14d`) |
| `isize` / `usize` | — | 8 B (64-bit) / 4 B (`wasm32`) | Ptr align | `intptr_t` / `size_t` | Target pointer width |
| `ptr` / `T*` | — | 8 B (64-bit) / 4 B (`wasm32`) | Ptr align | `void*` / `T*` | Opaque/typed raw pointer |
| `enum E` (simple) | `enum E : <base>` | 4 B (default) or `sizeof(base)` | Base align | `int32_t` or `<base>` | Allowed in `extern` FFI |
| `enum E` (rich) | — | Unboxed tag + max payload (or 8 B handle when boxed) | Max align | **Forbidden in FFI** | Compile error in `extern` |

### Target-Aware C Compatibility Aliases

The compiler provides built-in target-sensitive aliases that resolve according to `--target`:

- `c_char`, `c_uchar`, `c_short`, `c_ushort`, `c_int`, `c_uint`, `c_long`, `c_ulong`, `c_longlong`, `c_ulonglong`
- `c_size_t`, `c_ssize_t`, `c_ptrdiff_t`, `c_intptr_t`, `c_uintptr_t`, `c_float`, `c_double`, `c_wchar_t`

> [!NOTE]
> **`c_long` Width Difference:** On Windows x64 (LLP64), `c_long` is **4 bytes** (`i32`). On Linux/macOS x64 and AArch64 (LP64), `c_long` is **8 bytes** (`i64`). Always use `c_long` (not `long`) when binding C headers that use `long`.

---

## 3. Aggregate Layout Rules (`struct`, `union`, Bitfields)

### 3.1 `struct` (C Layout by Default)

Starting in v2 (`1.8.0-dev`), **every `struct` uses standard C layout by default**:
- Fields are placed in declaration order, padded to each field's natural alignment.
- Total `sizeof(S)` is rounded up to a multiple of `alignof(S)` (the maximum alignment among all fields).
- If a `struct` contains managed GC references (e.g., `string`, `class`, `list<T>`), it remains valid inside HP-HL (the GC traces those fields recursively), but it is **strictly rejected** at `extern` C boundaries.
- `class` instances remain heap-allocated GC objects with an 8-byte `ABI 200` header and are never C-layout compatible.

### 3.2 Layout Modifiers & Compile-Time Introspection

| Construct | Semantics |
| :--- | :--- |
| `[[packed]] struct S { ... }` | Sets field alignment to `1` byte with zero interior or trailing padding (`sizeof(S)` = exact sum of field sizes). |
| `[[alignas(N)]] struct S { ... }` | Forces minimum struct alignment to power-of-two `N` (must be `>= natural alignof`). |
| `union U { ... }` | C-compatible union: every member starts at `offsetof(U, m) == 0`; `sizeof(U)` = max field size rounded to max alignment. **GC-managed fields are forbidden** inside `union`. |
| `<int-type> field : <width>;` | C-style bitfield packed consecutively into storage units of 1, 2, 4, or 8 bytes; signed bitfields sign-extend on read. |
| `sizeof(T)` / `alignof(T)` / `offsetof(S, f)` | Evaluated as compile-time constants across primitives, enums, structs, unions, and fixed arrays. Combinable with `static_assert(...)`. |

### 3.3 Collections & `Span<T>` Memory Stride

- **`list<T>` and `Span<T>` (Scalars & Simple Enums):** Store elements packed at their **native C width** (`4B` for `int`/`f32`, `2B` for `i16`, `1B` for `u8`/`char`/`bool`, base width for simple enums) with `HPHL_HDR_NOSCAN_BIT` set so the GC never scans scalar arrays.
- **`list<PodStruct>` & `Span<PodStruct>`:** Contiguous C-layout storage with zero-copy `Span<PodStruct>` views.
- **Safety Guard:** Attempting `list<Struct>.Slice` or `Span<Struct> = list<Struct>` where element stride does not match C-layout struct stride is a **compile-time error** (preventing misaligned pointer casts).

---

## 4. C Calling Conventions & FFI Passing Rules

### 4.1 Struct-by-Value Classification (`ABI-001`)

When passing or returning a POD `struct S` by value in an `extern` C function:

| `sizeof(S)` | Parameter Passing | Return Value |
| :--- | :--- | :--- |
| **1, 2, 4, or 8 bytes** | Passed in a single integer register (`RCX`/`RDX`/`R8`/`R9` on Win64; `RDI`/`RSI`/… on SysV) | Returned directly in `RAX` |
| **> 8 bytes** (or non-power-of-two size like 3, 5, 6, 7 B on Win64) | Passed by hidden pointer to caller-allocated copy | Returned via hidden `sret` pointer in the first argument register (`RCX` on Win64 / `RDI` on SysV) |

### 4.2 Variadic C Functions (`...`) (`ABI-004`)

- Declared with `...` as the trailing parameter in `extern` functions only (forbidden on native HP-HL functions).
- **Default C Argument Promotions:** `float` (`f32`) is automatically promoted to `double` (`f64`); integers narrower than 32 bits (`i8`, `u8`, `i16`, `u16`, `bool`, `char`) are promoted to `i32`.
- **Win64 Shadow Register Rule:** Floating-point variadic arguments in the first 4 parameter slots are mirrored in both `XMM0..3` and the corresponding integer registers (`RCX`, `RDX`, `R8`, `R9`) as mandated by the Microsoft x64 ABI.

### 4.3 Explicit Calling Conventions (`ABI-008`)

Supported attributes on functions and `extern` blocks:
- `[[cdecl]]` — Standard C calling convention (`ccc`)
- `[[stdcall]]` — Win32 callee-cleanup (`x86_stdcallcc`)
- `[[fastcall]]` — Fast register convention (`x86_fastcallcc`)
- `[[win64]]` / `[[ms_abi]]` — Microsoft x64 ABI (`win64cc`)
- `[[sysv64]]` / `[[sysv_abi]]` — System V AMD64 ABI (`x86_64_sysvcc`)

### 4.4 Stateful Callbacks (`callback_bind`) (`ABI-006`)

`callback_bind(&fn, userdata)` binds a context pointer to a native C function pointer via a pre-compiled runtime trampoline, injecting `userdata` as the first argument without requiring global mutable state.

---

## 5. Hard Compile-Time FFI Prohibitions

> [!CAUTION]
> The compiler **strictly rejects** the following constructs at `extern` boundaries to guarantee memory safety and ABI soundness:
> 1. **Managed GC references inside `extern` structs or unions** (`string`, `class`, `list<T>`, `map<K, V>`, `set<T>`, `channel<T>`).
> 2. **Rich enums (enums with payloads)** as `extern` parameters, returns, or FFI struct fields.
> 3. **Non-`extern` variadic functions (`...`)**.
> 4. **Implicit integer narrowing** across FFI call sites without an explicit cast.

All ABI rules above are continuously verified against a GCC-compiled C shared library in `tests/native_abi/c_probe.c` (`tests/positive/abi_c_native_e2e.hphl`).
