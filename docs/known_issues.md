# Known Issues

This page tracks confirmed HP-HL issues that have a workaround but no final fix
yet. Each entry should include the affected versions, symptoms, root cause,
workaround, and the planned correction.

## GC is not thread-safe across spawned tasks

**Status:** open (workaround available)  
**Affected area:** runtime GC, `compiler/src/runtime/gc/gc.c`  
**Affected workloads:** two or more tasks allocating managed objects
(strings, classes, lists, maps, tuples) at the same time.  
**Not affected:** single-threaded programs, and tasks that only use
`mem_alloc`/raw pointers plus strings created before `spawn`.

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
