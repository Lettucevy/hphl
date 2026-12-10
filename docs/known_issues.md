# Known Issues

This page tracks confirmed HP-HL issues that have a workaround but no final fix
yet. Each entry should include the affected versions, symptoms, root cause,
workaround, and the planned correction.

> [!WARNING]
> **v2 living backlog (`1.8.0-dev` Pre-Release — Not for Production).** The
> language entries on this page track confirmed issues and resolutions on the
> road to v2. New items are added when discovered and marked **fixed** when
> implemented and tested. The canonical status page is [`v2-status.md`](v2-status.md),
> and binary/layout guarantees live in [`reference/abi.md`](reference/abi.md).

## `==` on a rich enum compares only the tag

**Status:** fixed in `1.4.0-dev` (v2)  
**Affected area:** language/backends, `compiler/src/semantic/semantic.cpp`,
`compiler/src/codegen/expr_hir.cpp`, `compiler/src/irgen/irgen.cpp`

Previously, for an enum with payloads (and `Option`/`Result`), `==`/`!=` compared only the variant tag in `+0` and ignored payloads (`Frozen(7) == Frozen(8)` was true).

Under v2, comparing rich enums with `==`/`!=` now requires `derive Equatable`. When `derive Equatable` is present, the compiler synthesizes a structural equality helper (`equ_<canon>`) that matches variant tags and deeply compares all payload fields. Rich enums without `derive Equatable` are rejected at compile time with `comparação ==/!= em enum com dados exige 'derive Equatable' (ou use match)`, preventing accidental tag-only equality bugs. Simple enums without payload continue comparing integer tags directly.

## `derive Equatable` on an enum is a no-op

**Status:** fixed in `1.4.0-dev` (v2)  
**Affected area:** language/parser/semantic, `compiler/src/frontend/parser.cpp`,
`compiler/src/semantic/semantic.cpp`

`derive Equatable` (accepted either prefix `derive Equatable enum E { ... }` or postfix `enum E derive Equatable { ... }`) now synthesizes value equality functions (`equ_<canon>(a, b) -> bool`) for rich enums. The synthesized method verifies matching tags and then compares each payload field component-wise. Simple enums use fast tag comparison. Both `hphlc` and `selfhost` parse and enforce this rule. Regression tests: `tests/positive/rich_enum_eq.hphl` and `tests/negative/rich_enum_eq_no_derive.hphl`.

## `print` on an enum printed the tag, not the variant name

**Status:** fixed in `1.4.0-dev` (v2)  
**Affected area:** language, `compiler/src/semantic/semantic.cpp`

`print(someEnum)` used to print the numeric tag, and `print` on an enum **with
a payload** was rejected outright. Under v2, `print`, `toString` and string
concatenation render the variant **name** for simple and rich enums alike
(payload ignored). Aliases render the first name.

**Migration:** the numeric tag is still available as `(int)e`.

## Surface cast `(E)n` does not parse

**Status:** fixed in `1.4.0-dev` (v2)  
**Affected area:** `compiler/src/frontend/parser.cpp`, `selfhost/`  

`(Dia)n` and `(Mod.Dia)n` now parse and convert an integer to a **simple** enum when `T` is declared in the file (preserving `(f)(2)` as a function-value call). Rich enum ↔ number, enum ↔ `float`/`double`, enum ↔ different enum, class from non-reference, and unknown target types are rejected. See `tests/positive/cast_enum_surface.hphl` + 6 negative tests, [`v2-status.md`](v2-status.md), and [`COMPAT.md`](../COMPAT.md).

**Workaround (for untrusted inputs):** use `E.FromInt(n)` (returns `Option<E>`) and `match`, since `(E)n` is unchecked by design. `(int)e` converts a simple enum to `int`.

## Reassigning a `list<T>` parameter or borrowed local inside a branch crashes / UAF

**Status:** fixed in `1.4.0-dev` (v2)  
**Affected area:** x64 & LLVM codegen, `compiler/src/codegen/codegen_main.cpp`, `compiler/src/codegen/expr_hir.cpp`, `compiler/src/irgen/irgen.cpp`  
**References:** [`adr/0001-gc-param-roots-and-conditional-list-ownership.md`](adr/0001-gc-param-roots-and-conditional-list-ownership.md), [`issues/001-conditional-list-ownership-gc-fallback.md`](issues/001-conditional-list-ownership-gc-fallback.md)

### Root Cause & Fix Summary
1. **x64 parameter slot zeroing:** Reassigning a `list<T>` parameter (even inside an untaken branch) added its parameter slot to `listSlots_`. The prologue then emitted `movq $0, slot` *after* `paramAsm`, overwriting the incoming caller argument with `NULL`. Fixed by tracking `paramSlots_`, skipping `paramSlots_` in prologue zero-init loops and `markListSlotOwned`, and registering ref-typed parameters as GC roots.
2. **Conditional borrowed-list epilogue free (x64 + LLVM):** Reassigning a borrowed local (`list<T> alias = holder.items; if (cond) alias = new list<T>();`) marked `alias` as owned, causing the epilogue to free `holder.items` along the untaken path. Fixed by guarding `Codegen::markListSlotOwned` and `Irgen::markTrackedLocalOwned` with `branchDepth_ > 0` and calling `markListSlotBorrowed` on borrowed list copies.
3. **Verified:** `tests/positive/gc_param_list_reassign.hphl` passes on `x64`, `llvm -O0`, and `llvm -O2`.

## GC is not thread-safe across spawned tasks

**Status:** fixed in `1.4.0-dev` (v2)  
**Affected area:** runtime GC / codegen, `compiler/src/runtime/gc/gc.c`, `compiler/src/irgen/irgen.cpp`  

### Fix Summary

1. **Thread-local roots and mark stacks (`HPHL_THREAD_LOCAL`):** In `compiler/src/runtime/gc/gc.c`, root sets, capacities, and mark stacks are now per-thread (`static HPHL_THREAD_LOCAL HphlThreadRoots hphl_thread_roots;`), registered into a global linked list `hphl_all_thread_roots` protected by `hphl_gc_lock()`.
2. **Coordinated root scanning during collection:** Minor GC collections and mark/sweep phases scan root sets across all active threads under the GC coordinator mutex.
3. **Lock statement allocation fix:** In `compiler/src/irgen/irgen.cpp`, `case HirStmtKind::Lock:` no longer sets `directAlloc = true;`. Spinlocks (`lock (this)`) do not allocate on the GC heap, eliminating spurious GC frame root tracking on locking operations.
4. **Verified:** `tests/positive/threads.hphl` passes reliably across multiple runs on both x64 and LLVM backends without crashes or heap corruption.

### Reporting a new occurrence

Include:

- the full `crash.log` (RuntimeTag, exception code, fault address);
- the HPHL commit/version and backend (`x64` or `llvm`);
- whether any `spawn`/`parallel` task allocates managed objects;
- the smallest reproducer you have, and the observed failure rate.
