# ADR-0001: GC Parameter Roots and Conditional List Ownership

**Status:** Accepted  
**Date:** 2026-12-01  

## Context
On the x64 backend, reassigning a `list<T>` parameter inside a function (e.g., `if (cond) parts = new list<T>();`) caused `markListSlotOwned` to append the parameter's stack slot to `listSlots_`. The prologue then emitted `movq $0, slot` *after* `paramAsm` had saved incoming register arguments, overwriting the caller's pointer with `NULL` and crashing with a `NullDereference` even when the branch was not taken.

A sister bug existed in both backends when a borrowed local (`list<T> alias = holder.items;`) was conditionally reassigned (`if (cond) alias = new list<T>();`): marking the slot owned caused the function epilogue to unconditionally call `hphl_list_free` on `holder.items` along the untaken path (use-after-free).

## Decision
1. **Track parameter slots explicitly (`paramSlots_`).** `this`, task/lambda env slots, and all formal parameters are inserted into `paramSlots_` in x64 codegen.
2. **Never zero parameter slots in prologue.** Prologue zero-initialization loops (`gcSlotsUnique`, `heapSlots_`, `listSlots_`) skip any slot in `paramSlots_`, preserving incoming arguments saved by `paramAsm`.
3. **Register ref-typed parameters as GC roots.** Formal parameters holding GC references (`Class` non-struct, `List`, `Map`, `Set`, `String`, `Tuple`) remain registered in `gcRefSlots_` so reassignments stay rooted across collections.
4. **Never transfer epilogue ownership to parameter slots or inside conditional branches.**
   - `Codegen::markListSlotOwned` ignores slots in `paramSlots_` and ignores unowned slots when `branchDepth_ > 0`.
   - `Irgen::markTrackedLocalOwned` ignores locals when `branchDepth_ > 0` (`genHirIf`, `genHirWhile`, `genHirFor`).
   - Borrowed list copy assignments (`list b = a` when `a` is not owned) call `markListSlotBorrowed`.

## Consequences
- Eliminates parameter nulling on x64 and conditional borrowed-list UAF on both x64 and LLVM (verified by `tests/positive/gc_param_list_reassign.hphl` on `x64`, `llvm -O0`, and `llvm -O2`).
- **Known trade-off:** Lists freshly allocated inside a branch into a previously borrowed variable are reclaimed by the GC rather than immediately at function epilogue; tracked in `docs/issues/001-conditional-list-ownership-gc-fallback.md`.
