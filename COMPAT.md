# Compatibility policy — HP-HL

This file exists because the v2 process requires it (the v2 plan is a living
backlog — see [`docs/v2-status.md`](docs/v2-status.md)):

> *"Nenhum breaking change de linguagem sem `COMPAT.md` + `[[deprecated]]` +
> guia de migração."*

Until this file existed, the rule had no home, and the language was free to
change semantics without a migration path.

## The policy

1. **A breaking change needs an entry here**, with the old syntax, the new
   syntax, and a mechanical migration.
2. **The old form gets `[[deprecated]]`** where the parser can accept it, so
   the compiler points at the fix instead of the migration guide pointing at
   the compiler.
3. **The change ships behind a language version.** The version is reported by
   `--version`, by the LSP `serverInfo`, and by the `RuntimeTag` in
   `crash.log` — all from `compiler/src/version.h` (single source of truth).
4. **The selfhost follows.** A language change is not done until the selfhost
   implements it too, or the gap is recorded here explicitly.

## Current language version

`1.8.0-dev` (Pre-Release — Experimental, Not Ready for Production; see [`compiler/src/version.h`](compiler/src/version.h) and Runtime ABI `200` in [`runtime/VERSION`](runtime/VERSION)).

## v2 is a living backlog

v2 is **in progress**. It has no release date or ETA: it ships when
**ProkionEngine is ready**. The list of v2 items is not a fixed scope — new
items are added whenever a gap is found and marked **Done** only when they are
implemented, tested on x64/LLVM and (for language changes) implemented by the
selfhost too. An item listed as open below is "not done yet", not "permanently
out of scope". The canonical status/backlog page is
[`docs/v2-status.md`](docs/v2-status.md).

**No push while on `dev-v2`.** The user signals when ProkionEngine is ready;
only then do we prepare the release and merge `dev-v2` → `main`.

## Breaking changes

### v2 — enums become a real type

**Status:** implemented in `1.8.0-dev` (language v2 pre-release). The engine
(`ProkionEngine`) is the validation harness (110/110 debug + 20/20 release).
The selfhost implements the same v2 enum rules, module visibility (`internal`),
and Phase 4 features, is byte-identical on the 45-target e2e (35 positive + 10
negative), and reaches bit-for-bit 3-stage bootstrap convergence (`stage2.s ==
stage3.s`), which are CI gates (`tests/scripts/test_selfhost_e2e.ps1`,
`tests/scripts/test_bootstrap.ps1`). See [`docs/v2-status.md`](docs/v2-status.md)
for the living backlog.

The root cause: `E.A` used to be typed as `int`, not as the enum type. That
single line is why `Dia d = 0;` compiled, why `Dia d = OtherEnum.X;`
compiled, and why ordering two enum variables was an error.

#### Settled rules

- `E.A` has type `E`.
- No implicit conversion between `int` and an enum, in either direction.
- `(int)e` is allowed for **simple** enums (it yields the tag). Casting a
  **rich** enum (one with payloads) to `int` is a compile error.
- `(E)n` is a surface cast from an integer to a **simple** enum (`Dia d =
  (Dia)n;`), including the qualified form `(Mod.Dia)n`; `(E)e` for the same
  enum is a no-op. It is unchecked by design — use `E.FromInt(n)` (returns
  `Option<E>`) when the tag comes from outside. Rich enum ↔ number,
  enum ↔ `float`/`double`, enum ↔ a different enum and `(Class)nonRef` are
  compile errors. `(T)(expr)` is only read as a cast when `T` is declared in
  the file, so `(f)(2)` keeps calling a function value.
- `==`/`!=` only between values of the **same** enum. Cross-enum comparison is
  a compile error.
- `<`, `>`, `<=`, `>=` only between the same enum and only with
  `derive Comparable`. Otherwise compare `(int)a < (int)b`.
- Arithmetic, `++`/`--`, `~` and unary negation on an enum are compile errors;
  cast to `int` first.
- Enum values accept integer constant expressions: literals (including
  negative), unary `-`/`~`, `+ - * / %`, `& | ^ << >>`, parentheses and
  references to **earlier** variants of the same enum (`B = A + 1`). Calls,
  variables, floats, division by zero and forward references are compile
  errors.
- `switch` accepts a **simple** enum subject. A `case` label may be an integer
  tag or the variant name (`Dia.SEG`, or `Mod.Dia.SEG` for an imported
  module). A label from another enum, an unknown variant, or an enum label on
  an integer subject is a compile error. Duplicate labels are a compile error:
  the comparison is by resolved value, so `case 0:` plus `case Dia.SEG:` (when
  `SEG == 0`) and two aliases of the same value are rejected. A rich enum is
  rejected as a `switch` subject; use `match`.
- `print`, `toString` and string concatenation render the **variant name**.
  Aliases (two names for the same value) render the first name. For a rich
  enum the name is rendered and the payload is ignored. For the numeric tag,
  use `(int)e`.
- Simple enums (`enum E` or `enum E : <int-type>`) are accepted in `extern`/FFI signatures and passed/returned at their base type width (default `i32`). Rich enums (with payloads) remain strictly rejected in FFI.
- `internal enum` is visible only inside its module; `public` is the default.
- `enum E : <int-type>` (`u8`, `i16`, `i32`, `i64`, `byte`, etc.) is supported for simple enums. Nested enums, generic enums, and top-level `private`/`protected` enums are **compile errors**.

#### What breaks

| Before | After | Migration |
|---|---|---|
| `int d = Dia.QUINTA;` | error — `Dia.QUINTA` is now type `Dia` | `int d = (int)Dia.QUINTA;` |
| `Dia d = 0;` | error — no implicit int→enum | known value: `Dia d = Dia.SEG;`; runtime value: `Dia.FromInt(n)` + `match` |
| `Dia d = OtherEnum.X;` | error — enum types are distinct | use the right enum, or `Dia.FromInt((int)OtherEnum.X)` |
| `a == b` (different enums) | error | compare `(int)a == (int)b` if that is really intended |
| `a < b` (same enum, no derive) | error | add `derive Comparable` to the enum, or compare `(int)a < (int)b` |
| `d + 1`, `d++`, `-d` | error | `(int)d + 1` (the result is `int`; convert back with `FromInt` if needed) |
| `switch (d)` over an enum-typed variable | **accepted for simple enums**; `case` labels may be tags or variant names | prefer `case Dia.A:`; `match (d) { Dia.A => ... }` when exhaustiveness matters |
| `print(d)` prints the tag | prints the variant name | `print((int)d)` for the numeric form |
| `enum E { A = 1 }` in an `extern` signature | still an error — FFI does not accept enums | use `int` at the boundary |
| `enum E : T { ... }` | error — the base type is not supported | remove `: T` |
| `enum` nested in a class | error — nested enums are not supported | move the enum to module level |
| `enum E<T> { ... }` | error — generic enums are not supported | use `Option<T>` / `Result<T, E>` |
| `private enum E { ... }` / `protected enum` | error — top-level enums are `public` or `internal` | use `internal` for module visibility |
| `internal enum E` used from another module | error — the modifier is now enforced | make it `public`, or keep the use inside the module |

#### What improves

- `match` over an enum keeps real exhaustiveness checking over the variants
  (and now also covers the name-rendering rewrite used by `print`).
- Two different enums can no longer be compared or assigned to each other by
  accident.
- `print`/`toString`/concatenation agree with the DAP, which already showed
  the variant name.
- `switch` labels can name the variant instead of hard-coding its tag, so
  reordering or renumbering an enum no longer silently changes the branch.
- `(E)n` is now available when the tag is known to be valid; `E.FromInt(n)`
  remains the checked path for untrusted input.

#### Resolved v2 items (formerly open)

All four previously open v2 enum & selfhost items have been resolved in
`1.4.0-dev` (see [`docs/v2-status.md`](docs/v2-status.md)):

- [x] Rich-enum `==`/`!=` structural value equality via `derive Equatable`
  (comparing without `derive Equatable` is a compile error).
- [x] `derive Equatable` on enums synthesizes structural comparison helpers.
- [x] Simple enums (`enum E` and `enum E : <int-type>`) accepted in
  `extern`/FFI signatures at their base-type width (rich enums remain rejected).
- [x] Selfhost module visibility (`internal`) and top-level `private`/`protected`
  enum enforcement (`SH-001`), verified in `test_selfhost_e2e.ps1` and
  3-stage bootstrap.

#### Migration guide

The bulk of the migration is mechanical: wherever an enum value was assigned
to an `int` or read as one, add `(int)`. Wherever an `int` was assigned to an
enum, name the variant or use `E.FromInt` + `match`. The compiler's
`[[deprecated]]` attribute is not usable here — the old form is not
deprecatable, it is simply an error under the new rules — so the migration is
driven by the error messages.

```hp-hl
// before (v1)                    // after (v2)
int d = Dia.QUINTA;                int d = (int)Dia.QUINTA;
Dia e = 0;                         Dia e = Dia.SEGUNDA;
Dia f = (Dia)n;                    Option<Dia> f = Dia.FromInt(n);
if (d < e) { ... }                 if ((int)d < (int)e) { ... }   // or derive Comparable
print(d);                          print(d);                      // now prints "QUINTA"
```

The engine migration (102/102 checks, x64 + LLVM) is the reference diff for
this guide.

### Fixed in `1.4.0-dev` — not breaking

The three enum bugs fixed in this cycle were **behaviour changes in the
broken direction**, not intentional semantics:

- The LLVM/IR backend compiled **no** program at all (the `SBType::Int64`
  case was missing from the IR switch). Code that did not compile now does.
- `match` over a rich enum with explicit tag values **crashed the compiler**.
- A rich enum cell was allocated with a fixed 16 bytes in the IR backend,
  overflowing the heap with 2+ payloads.
- `return (int)e;` was parsed as a tuple literal and failed. The parser now
  only treats `return (...)` as a tuple when there is a top-level comma, so
  the v2 migration form works.

Programs that relied on the old behaviour did so by accident, and were
already broken. See `CHANGELOG.md` for the details.

### Fixed in `1.4.0-dev` — rejects silently ambiguous programs

- **Duplicate variant names in an enum are now a compile error.** Before,
  `enum E { A, B, A }` was accepted and `findEnumEntry` returned the first
  match, so `E.A` and a `match` arm on `A` could resolve to different entries
  with no diagnostic. No valid program can depend on this: the two entries
  are indistinguishable by name and the source does not say which one is
  meant. Duplicate **values** (aliases) remain legal.
- **Negative enum values are now accepted** (`Erro = -1`). This is purely
  additive: the parser used to reject the sign token even though the tag is a
  signed `i64`. No migration needed.
- **Enum values accept integer constant expressions** (`A = 1 + 1`,
  `B = A + 1`, `C = 1 << 4`). Purely additive: every literal-only enum keeps
  the same values. Forward references, calls and variables are compile errors.

### v2 — Strict integer narrowing, `ptr`, container invariance & control-flow soundness (`EDGE-001`..`EDGE-007`)

**Status:** implemented in `1.4.0-dev` (RoadToV2Definitive Phase 4; runtime ABI bumped to `200`).

#### What breaks

| Before | After | Migration |
|---|---|---|
| `int small = big64;` / `u32 x = signedInt;` | error — implicit narrowing or signed↔unsigned mismatch (`EDGE-004`) | explicit cast: `int small = (int)big64;`, `u32 x = (u32)signedInt;` |
| `u8 b = 256;` / `u8 b = -1;` | error — untyped integer literal out of target range (`EDGE-004`) | fix literal value or explicit cast |
| `ptr p = 42;` / `ptr p = addr64;` | error — only `null` or constant literal `0` converts implicitly to `ptr` (`EDGE-004`) | explicit cast: `ptr p = (ptr)42;`, `ptr p = (ptr)addr64;` |
| `list<Dog> → list<Animal>` / `Span<i64> → Span<i32>` | error — mutable containers (`list<T>`, `Span<T>`, `map<K,V>`, `set<T>`) are invariant (`EDGE-003`) | match exact element type |
| `match` with partial sub-patterns (`Some(1)` without wildcard, `[0, ..r]`) | error — full Maranget exhaustiveness matrix reports missing concrete witness (`EDGE-001`) | add missing arm or wildcard `_` |
| `extern` structs with nested GC structs, `Option`/`Result`/`Span`/tuples/rich enums | error — recursive FFI validation (`EDGE-002`) | pass flat C-layout POD structs or `ptr` at the FFI boundary |
| Non-`void` function falling off the end, reading uninitialized scalar local, dereferencing variable that may be `null` on one `if` branch, `break`/`continue` outside loop/switch | error — sound control-flow & dataflow checks (`EDGE-005`) | return on all paths, initialize locals, guard `!= null` |
| Constant `/ 0`, `% 0`, `MIN / -1`, shift `< 0` or `>= bits`, cyclic value `struct` | error — compile-time UB & cycle rejection (`EDGE-007`) | fix expression or break cycle via class/pointer |

