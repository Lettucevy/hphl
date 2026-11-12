# Known Issues

This page tracks confirmed HP-HL issues that have a workaround but no final fix
yet. Each entry should include the affected versions, symptoms, root cause,
workaround, and the planned correction.

## Enum features that are parsed but silently ignored

**Status:** open (no workaround needed — the feature simply does not apply)  
**Affected area:** language, `compiler/src/frontend/parser.cpp`,
`compiler/src/semantic/semantic.cpp`  
**Affected workloads:** any program using an enum with an explicit base type,
a nested enum, or a visibility modifier.

These are documented here because the compiler **accepts** the syntax without
complaining, so a reader of the code can reasonably believe the feature is
active. In each case it is not.

| Written | What actually happens | Where |
|---|---|---|
| `enum Cor : int { ... }` | The base type is parsed and then **discarded**. Every enum uses the same fixed representation. | `parser.cpp:769-772`; `EnumDecl::baseType` is written but never read |
| `enum Game { enum Difficulty { Easy } }` | The nested enum is parsed into `ClassDecl::enums` and **never registered as a type**. `Game.Difficulty.Easy` does not resolve. | `parser.cpp:740-747`; `ast.h:93` |
| `internal enum E { ... }` | The visibility modifier is parsed but **never applied** to the enum, so `internal` enums leak out of their module. | `parser.cpp:476-480`, `parser.cpp:590-597` |
| `enum E { A = 1 + 1 }` | Rejected: only an integer literal is accepted as a value. | `parser.cpp:791-792` |

**Fixed in `1.4.0-dev`:** `enum E { A = -1 }` is now accepted (the sign is
part of the value), and `enum E { A, A }` is now a **compile error** instead
of silently keeping the first entry. See `CHANGELOG.md`.

**Workaround:** declare enums at module top level, without a base type, and
with unique variant names.

**Planned correction:** the v2 enum work (see `COMPAT.md`) reworks enum
typing and representation; each of these rows is either implemented or turned
into a compile error — silently accepting syntax that does nothing is the
part that has to go.

## `==` on a rich enum compares only the tag

**Status:** open (changing in v2)  
**Affected area:** language/backends, `compiler/src/codegen/expr_hir.cpp`,
`compiler/src/irgen/irgen.cpp`

For an enum with payloads — and for `Option`/`Result`, which use the same cell
layout — `==`/`!=` compare the variant tag in `+0` and ignore the payload.
`Frozen(7) == Frozen(8)` is true, and `Some(1) == Some(2)` is true. Comparing
the cell handles instead would always be false, because each construction
allocates a new cell.

The LLVM backend used to compare handles (always false) and the x64 backend
lost the lhs tag when the rhs was an inline constructor (the `calloc` call
clobbers `%rdx`). Both are fixed in `1.4.0-dev`; the tag-only contract is now
consistent across backends.

**Workaround:** use `match` when the payload matters.

**Planned correction:** v2 defines value equality (tag + payload) for enums
with data; see `COMPAT.md`.

## `derive Equatable` on an enum is a no-op

**Status:** open  
**Affected area:** language, `compiler/src/semantic/semantic.cpp:3647-3657`

`derive Equatable` on an enum compiles and changes nothing: the derived
equality path only exists for classes, and enums fall through to the generic
integer comparison. `derive Comparable` does work, but only against an
**integer** operand — comparing two enum-typed variables is rejected with
*"comparação exige números"*.

**Workaround:** compare enums with `==`, and order them against an integer.

## `print` on an enum prints the tag, not the variant name

**Status:** open (changing in v2)  
**Affected area:** language, `compiler/src/semantic/semantic.cpp:4450-4459`

`print(someEnum)` prints the numeric tag. There is no `.name` accessor and
no name-based serialization outside the DAP debugger
(`compiler/src/dap/formatting.inc`). `print` on an enum **with a payload** is
rejected outright: *"print de enum com dados não suportado; use match"*.

**Workaround:** use `match` to turn the enum into a string.

**Planned correction:** v2 makes `print(enum)` print the variant name.

## GC is not thread-safe across spawned tasks

**Status:** open (workaround available)  
**Affected area:** runtime GC, `compiler/src/runtime/gc/gc.c`  
**Affected workloads:** two or more tasks allocating managed objects
(strings, classes, lists, maps, tuples) at the same time.  
**Not affected:** single-threaded programs, and tasks that only use
`mem_alloc`/raw pointers plus strings created before `spawn`.

> **Also visible on the LLVM/IR backend.** `tests/positive/threads.hphl`
> fails there with `0xC0000374` (heap corruption) on most runs, and
> occasionally hangs instead of crashing. It passes on the x64 backend.
> This is the same GC race, not a separate IR bug: `threads.hphl` spawns
> five tasks, and the ones that call `ga.Creditar(1)` take a `lock` — which
> allocates a managed object inside the task. Whether the race is hit
> depends on CPU contention, so the failure is intermittent.
>
> It was only visible once the test suite started **executing** the
> backend's binaries — until then the LLVM backend was only checked for
> "it compiled", and a program that compiles to a heap-corrupting binary
> counted as a pass.

### Symptoms

- Intermittent process exit with `0xC0000374`
  (`STATUS_HEAP_CORRUPTION`) on Windows.
- The crash may happen after a `spawn` while the parent and the child both
  allocate managed objects.
- Reproduced on both the x64 and LLVM backends. In
  `CompassNetwork/tests/upnp_test.hphl`, a spawned fake TCP IGD and the main
  thread allocated strings concurrently; the test failed roughly once every
  five runs before the workaround.

### Cause

The GC registry and collection state are process-wide globals without
synchronization:

- `gc_registered_young`, `gc_registered_old`, counts and capacities;
- `gc_young_age`, `gc_map` and related tables;
- the collection-in-progress flag and current collection state.

`hphl_gc_register`, `hphl_gc_register_old`, `hphl_gc_unregister`,
`hphl_gc_alloc_array`/`hphl_shared_alloc` and
`gc_maybe_collect_on_alloc` mutate that state. Two tasks allocating at the
same time can race on `realloc` and table writes, corrupting the heap. A
collection triggered by one task can also run while another task still holds
managed references that are not visible to the collector.

Adding a lock only around `register`/`unregister` is **not sufficient**: a
minor/major collection must also stop the other tasks and scan their roots.

### Workaround

Do **not** allocate managed memory inside long-running `spawn`ed tasks until
this issue is fixed.

Use the raw-memory primitives instead:

- `mem_alloc`, `mem_free`;
- `mem_peek_u8`, `mem_poke_u8`, `mem_peek_u32`, `mem_poke_u32`, etc.;
- `hphl_tcp_recv_bytes`/`hphl_tcp_send_bytes` with explicit lengths;
- strings and response bodies created **before** `spawn` and kept reachable
  through globals;
- atomics or fixed buffers to communicate results back to the main task.

Reference implementation:
`C:\Projetos\CompassNetwork\tests\upnp_test.hphl` — `PtrFind`,
`ReadRawTcp`, `PrepareFake` and `FakeServe`. `PrepareFake` builds all HTTP
responses and allocates the request buffers before the task starts;
`FakeServe` only uses raw memory and direct net externs.

This is a workaround, not a guarantee. The safe long-term rule remains: keep
the Compass core cooperative and single-threaded, and confine concurrency to
tasks that do not allocate managed objects.

### Planned fix

1. Add a global GC coordinator (mutex + collection state machine).
2. Implement stop-the-world for allocation/collection:
   - park all runtime tasks at safepoints;
   - scan every task's roots and stack;
   - resume after the collection.
3. Or replace the global young/old tables with per-thread young arenas and a
   coordinated promotion/sweep phase.
4. Add a regression test with several tasks allocating strings, classes and
   lists while forcing minor/major collections (`gc()` and
   `HPHL_GC_PRESSURE`), on x64 and LLVM, repeated enough times to catch races.
5. Keep the `TODO(thread-safety)` block at the top of
   `compiler/src/runtime/gc/gc.c` in sync with the final design.

### Reporting a new occurrence

Include:

- the full `crash.log` (RuntimeTag, exception code, fault address);
- the HPHL commit/version and backend (`x64` or `llvm`);
- whether any `spawn`/`parallel` task allocates managed objects;
- the smallest reproducer you have, and the observed failure rate.
