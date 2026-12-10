# Issue 001: Conditional Borrowed-List Reassignment Relies on GC Fallback

**Status:** Open  
**Area:** `compiler/src/codegen/codegen_main.cpp` (`markListSlotOwned`), `compiler/src/irgen/irgen.cpp` (`markTrackedLocalOwned`)  

## Current Hack / Approximation
When a borrowed `list<T>` local (e.g., `list<T> alias = holder.items;`) is reassigned to a fresh `new list<T>()` inside an `if`/`while`/`for` (`branchDepth_ > 0`), both backends conservatively skip marking the slot as epilogue-owned. That prevents an unconditional `hphl_list_free` from freeing `holder.items` on the untaken path, delegating reclamation of the conditionally allocated list to the GC instead of immediate epilogue release.

## Impact
- Completely memory-safe (no UAF, no permanent leak since lists are GC-allocated).
- Slightly delays memory reuse until the next minor GC cycle for conditionally overwritten borrowed list locals.

## Desired Fix
Either retire manual epilogue `hphl_list_free` completely in favor of unified GC reclamation for `list<T>`, or track per-slot ownership via a dynamic stack bit when a slot transitions between borrowed and owned across control-flow merges.
