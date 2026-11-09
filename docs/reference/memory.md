# HP-HL Memory Architecture & Policies

HP-HL provides a **multi-paradigm memory system** combining zero-overhead stack value types, explicit memory policies (`arena`, `pool`, `shared`, `threadlocal`), and a high-throughput **Generational Moving/Compacting Garbage Collector**.

---

## 1. Memory Policies

HP-HL allows programmers to declare the lifetime and storage strategy of any variable or object:

| Policy | Lifetime | Allocation Subsystem | GC Tracing? | Thread-Safe? |
| :--- | :--- | :--- | :--- | :--- |
| **`stack`** | Lexical function scope | Frame stack pointer (`%rsp`) | **No** (0 ns overhead) | Confined to thread |
| **`heap`** | Managed object lifetime | Generational Tri-color GC | **Yes** | Cooperative |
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

---

## 3. Unmanaged & Raw Memory Primitives

For graphics pipelines (Vulkan), high-throughput networking, and database caches, HP-HL allows bypassing the GC entirely using raw pointers (`ptr`) and the `mem_*` builtins:

```hphl
// Allocate 1 MB off-heap buffer completely invisible to the GC
ptr rawBuffer = mem_alloc(1024 * 1024);
try {
    mem_zero(rawBuffer, 1024 * 1024);
    // Transmit buffer to GPU...
} finally {
    mem_free(rawBuffer);
}
```

---

## 4. Deterministic Resource Management (RAII)

Operating system resources (file descriptors, sockets, GPU device handles) are managed deterministically via `try` / `finally`:

```hphl
module app.resource;

void ProcessFile(string path) {
    ptr handle = OpenFile(path);
    try {
        // Read and write operations
    } finally {
        // Guaranteed execution even on panics or exceptions
        CloseFile(handle);
    }
}
```
