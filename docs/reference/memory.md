# HP-HL Memory Architecture, Policies & Generational GC (`1.8.0-dev`)

> [!WARNING]
> **EXPERIMENTAL PRE-RELEASE (`1.8.0-dev` · Runtime ABI `200`):** Generational GC internals, unboxed value representations, and escape analysis rules are actively evolving before `2.0.0`. See [`abi.md`](abi.md) for exact 8-byte GC header and C-stride binary guarantees.

HP-HL provides a **multi-paradigm memory system** combining zero-overhead stack value types, unboxed `Span<T>`/`Option<T>`/`Result<T, E>`, interprocedural escape analysis, explicit memory policies (`arena`, `scratch`, `pool`, `shared`, `threadlocal`), static `@nogc`/`[[no_gc]]` verification, and a thread-safe **Generational Garbage Collector (`ABI 200`)** with 8-byte headers, `O(young + remembered)` Minor GC, cooperative STW safepoints, incremental Major GC (`gc_step_us`), and Small String Optimization (SSO ≤ 23 B).

---

## 1. Memory Policies

HP-HL allows programmers to declare the lifetime and storage strategy of any variable or object:

| Policy | Lifetime | Allocation Subsystem | GC Tracing? | Thread-Safe? |
| :--- | :--- | :--- | :--- | :--- |
| **`stack`** | Lexical function scope | Frame stack pointer (`%rsp`) | **No** (0 ns overhead) | Confined to thread |
| **`heap`** | Managed object lifetime | Generational GC (`ABI 200`, 8B header, TLS roots, incremental Major GC) | **Yes** | **Yes** (TLS roots + coordinator lock) |
| **`arena`** | Function frame lifetime | Chained Block Bump Allocator | **No** (Freed in bulk at exit) | Local to frame |
| **`pool`** | Size-segregated recycling | Segregated Free-List Bins | **No** (Manual recycling) | Yes (via spinlock) |
| **`shared`** | Explicit shared ownership | Atomic Reference Counting | **No** (Immediate free on ref=0)| Yes |
| **`threadlocal`** | Thread lifetime | Thread-Local Storage (TLS) | **No** | Isolated to thread |

### Example:
```hphl
// Stack-allocated value: 0 bytes GC overhead
struct Transform { float x, y, z; }
Transform t;

// Arena allocation: freed in bulk when the function returns
arena int[] scratch = new int[1024];

// Heap allocation: managed by the generational GC
heap Jogador player = new Jogador("Atlas");
```

---

## 2. Generational Garbage Collector

For dynamic object graphs (`class`, `string`, `list<T>`, `map<K, V>`), HP-HL features an advanced **conservative generational moving/compacting GC**:

### 2.1 Young & Old Generations
- **Young Generation (Nursery):** New objects are created in the nursery. Minor collections scan only young objects and active references.
- **Old Generation (Tenured):** Long-lived objects that survive collection thresholds are promoted in-place into the old generation (`HPHL_HDR_GEN_BIT`).
- **Leaf Optimization (`HPHL_HDR_NOSCAN_BIT`):** Leaf objects (byte buffers, pixel data, plain strings) are tagged with `HPHL_HDR_NOSCAN_BIT`. The GC skips tracing their interior contents, reducing pause times by up to 90%.

### 2.2 Inline Write Barriers
When an object in the Old Generation is mutated to reference a Young Generation object (`old.field = young`), the compiler automatically emits an inline bit-test:
- Fast path: Single bit test instruction `btq $49, -8(%rcx)`. If the target is young, execution continues immediately without function calls.
- Slow path: Invokes `hphl_write_barrier_slow` to add the field address to the remembered set / card table.

### 2.3 Collection Memory Layout & C-Width Stride (`list<T>` and `Span<T>`)
Per **ADR-0004**, collections in HP-HL match standard C widths in memory:
- **C element width (`typeSizeC`):** `list<int>` and `Span<int>` store 4 bytes per element; `f32`/`float` 4 bytes; `i16`/`u16` 2 bytes; `u8`/`char`/`bool` 1 byte; `enum` stores its underlying integer size (default 4 bytes).
- **Managed references / classes:** `list<string>`, `list<class>`, and other pointer handles store 8-byte pointer slots and are scanned by the GC.
- **Deterministic GC Scanning:** `HphlList` sets `HPHL_HDR_NOSCAN_BIT` when `scan == 0` (e.g. for `list<int>`, `list<float>`), completely exempting the buffer from GC root tracing and avoiding false pointer chasing. Write barriers are also omitted for non-scanned collections.
- **Zero-Copy Views (`Span<T>`):** `Span<T>` represents a non-owning fat pointer (`{ ptr data, int length }`) with element stride equal to `typeSizeC(T)`. A `Span<int>` can directly view a fixed array (`int[N]`), dynamic `list<int>`, or an unmanaged off-heap buffer with zero overhead.
- **Slice Safety:** Slicing a `list<Struct>` or creating `Span<Struct>` from `list<Struct>` is rejected at compile time because `list<Struct>` contains boxed heap handles (`8B`) while `Span<Struct>` expects contiguous C-layout structs (`typeSizeC(Struct)`).

---

## 3. Unmanaged & Raw Memory Primitives

For graphics pipelines (Vulkan), high-throughput networking, and database caches, HP-HL allows bypassing the GC entirely using raw pointers (`ptr`) and the `mem_*` builtins:

```hphl
// Allocate 1 MB off-heap buffer completely invisible to the GC
ptr rawBuffer = mem_alloc(1024 * 1024);
defer mem_free(rawBuffer);

mem_zero(rawBuffer, 1024 * 1024);
// Transmit buffer to GPU... (mem_free runs deterministically on scope exit)
```

---

## 4. Deterministic Resource Management (`defer`)

Operating system resources (file descriptors, sockets, GPU device handles) are managed deterministically at scope exit via `defer` (executed in LIFO order; HP-HL does **not** have a `finally` block):

```hphl
module app.resource;

void ProcessFile(string path) {
    ptr handle = OpenFile(path);
    defer CloseFile(handle); // Guaranteed execution on scope exit
    // Read and write operations
}
```
