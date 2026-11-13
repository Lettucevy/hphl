# HP-HL v2 — Status and Living Backlog

**Status:** in progress.  
**Release date:** none — there is no ETA.  
**Release criterion:** v2 ships when **ProkionEngine is ready**. The engine is
the validation harness; the selfhost follows and must stay byte-identical.

**Release process:** while the work is on `dev-v2`, **nothing is pushed**. The
user gives the signal when ProkionEngine is ready; only then do we prepare the
release and merge `dev-v2` → `main`. Until that signal, every change stays
local and the backlog keeps moving.

This page is the canonical backlog for v2. It is a **living document**, not a
fixed scope:

- New items are added whenever a gap is found (compiler, docs, selfhost or
  engine migration).
- An item is marked **Done** only when it is implemented, covered by tests on
  x64 and LLVM, and — for language changes — implemented by the selfhost too.
- **Open** and **Needs decision** mean "not done yet", not "permanently out of
  scope". Any item can move to Done in a later drop.

When adding an item, give it a status and a one-line note; link to
[`known_issues.md`](known_issues.md) when there is a workaround or a detailed
diagnosis. The compatibility policy and migration guide live in
[`COMPAT.md`](../COMPAT.md).

## Done

| Item | Notes |
|---|---|
| Enum is a real type | `E.A` has type `E`; no implicit `int` ↔ enum conversion in either direction. |
| Explicit conversions | `(int)e` for simple enums; rich enum → `int` is an error. `E.FromInt(n)` returns `Option<E>`. |
| Equality | `==`/`!=` only between values of the same enum. |
| Ordering | `<`, `>`, `<=`, `>=` only between the same enum and only with `derive Comparable`. |
| Arithmetic on enums | `+`, `-`, `*`, `/`, `++`/`--`, `~` and unary negation are compile errors; cast to `int` first. |
| `switch` | Accepts a simple enum subject; `case` labels accept an integer tag or `Enum.Variant` / `Mod.Enum.Variant`; cross-enum, unknown-variant and enum-on-int labels are errors. Duplicate labels (same resolved value, including aliases and `case 0:` + `case Dia.SEG:`) are a compile error in both compilers. Rich enums are rejected (use `match`). Regression: `tests/positive/switch_enum_names.hphl` + 2 duplicate-label negatives. |
| `print`/`toString`/concatenation | Render the **variant name** (D4). Aliases render the first name; rich enums ignore the payload. |
| Layout and GC | Simple enum in `layout(C)` is i32 (4 bytes) and is not a GC pointer; a rich enum is a GC pointer and is forbidden as a `layout(C)` field. |
| Debugger | DAP formats enum values by variant name. |
| Reflection | `VarGetI`/`VarSetI` (kind 8) work via explicit int ↔ enum conversion; rich enums stay out of the Inspector. |
| Diagnostics | Duplicate variant names are a compile error; negative values (`Erro = -1`) are accepted. |
| Enum constant values | A variant value is an integer constant expression: literals, unary `-`/`~`, `+ - * / %`, `& | ^ << >>`, parentheses, and references to **earlier** variants of the same enum (`B = A + 1`). Calls, variables, floats, division by zero and forward references are compile errors. The selfhost parses shifts and evaluates the same forms. Regression: `tests/positive/enum_const_values.hphl` + 5 negatives; the positive is in the e2e corpus. |
| Silent enum syntax | `enum E : T`, nested enums and generic enums are compile errors; `internal enum` is enforced (visible only inside its module); top-level `private`/`protected` enums are errors. |
| Cast in `return` | `return (int)e;` was parsed as a tuple literal and failed. The parser now only treats `return (...)` as a tuple when a top-level comma is present. Regression: `tests/positive/internal_enum.hphl`. |
| Surface `(E)n` cast | `(Dia)n` and `Mod.Dia.n` parse and convert an integer to a **simple** enum; `(Dia)d` (same enum) is a no-op. `(T)(expr)` is a cast only when `T` is declared in the file, so `(f)(2)` still calls a function value. Rejected: rich enum ↔ number, enum ↔ float/double, enum ↔ different enum, class from a non-reference, unknown target type. Regression: `tests/positive/cast_enum_surface.hphl` + 6 negatives. The resolved cast target is stored in the AST so the LLVM backend uses the enum's integer type (it previously emitted `ptr`). Selfhost implements the same rules. |
| Engine migration | ProkionEngine migrated to v2 typing and is the validation harness (102/102 checks, x64 + LLVM). |
| Selfhost parity | Selfhost compiles under v2, enforces the same enum rules, cast rules and switch-label grammar, and implements D4. Byte-identical e2e on 26 targets; the e2e is a CI gate. Module visibility is not implemented (see Open). |
| E2E harness | The selfhost driver now exits non-zero on semantic errors or a missing source (it returned 0 before). The e2e also removes the previous `selfhost_demo.s` before each target, so a failed compile cannot reuse the previous target's assembly. |
| Documentation | `COMPAT.md` policy + migration guide and the enum section in the language reference. |
| Struct-field patterns | Found while bringing the selfhost to parity: `HirLoadAt` now reads fields/elements at the type width instead of always 8 bytes. Regression: `tests/positive/struct_pattern_fields.hphl`. |

## Open

| Item | Notes |
|---|---|
| Rich-enum value equality | `==`/`!=` still compare only the tag (`Frozen(7) == Frozen(8)` is true). Use `match` when the payload matters. See [`known_issues.md`](known_issues.md). |
| `derive Equatable` on an enum | Accepted but currently a no-op; enums use the backend's built-in comparison. |
| Enum in `extern`/FFI | Still rejected; pass an `int` at the boundary and convert explicitly. Decide whether v2 gets a first-class boundary representation. |
| Serialization by name | `"OK"` ⇄ enum is not implemented. Decide whether it belongs to v2 or to a later language drop. |
| Selfhost module visibility | The selfhost does not implement modules/visibility, so `internal enum` is public there. `hphlc` enforces it; the gap is recorded in `COMPAT.md` (policy §4). |

## Needs decision — scope

| Item | Notes |
|---|---|
| Rich-enum reflection in the Inspector | Rich enums are currently omitted. Decide whether the Inspector should show the variant name and payload. |
| Methods in enum / `impl` blocks | A larger language feature, not an enum-specific gap. Decide whether it is part of v2 or a separate language drop. |

---

_Last updated: 2026-11-13._
