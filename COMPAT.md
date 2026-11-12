# Compatibility policy — HP-HL

This file exists because the v2 roadmap requires it:

> *"Nenhum breaking change de linguagem sem `COMPAT.md` + `[[deprecated]]` +
> guia de migração."*
> — `DOCSLOCAIS/archive/ROADMAP_V2.md`, §3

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

`1.4.0-dev` (`compiler/src/version.h`).

## Breaking changes

### Planned — v2: enums become a real type

**Status:** planned, not yet implemented. The design decisions marked *TBD*
below are open; the ones not marked are settled.

The root cause: `E.A` is currently typed as `int`, not as the enum type
(`compiler/src/semantic/semantic.cpp:3505`). That single line is why
`Dia d = 0;` compiles, why `Dia d = OtherEnum.X;` compiles, and why ordering
two enum variables is an error.

#### What breaks

| Before | After | Migration |
|---|---|---|
| `int d = Dia.QUINTA;` | error — `Dia.QUINTA` is now type `Dia` | `int d = (int)Dia.QUINTA;` |
| `Dia d = 0;` | error | `Dia d = (Dia)0;` *(TBD: whether the int→enum cast is allowed at all)* |
| `Dia d = OtherEnum.X;` | error — enum types are distinct | name the right enum |
| `d1 < d2` (both enum-typed) | error — no longer "comparação exige números" | *(TBD: `Comparable` is expected to fix this)* |
| `d + 1` (enum-typed variable) | error | *(TBD)* |
| `switch (d)` over an enum-typed variable | error — *"switch exige valor inteiro"* | *(TBD: enable `switch` for enums, or deprecate `switch` in favour of `match`)* |
| `print(d)` prints `2` | prints `QUINTA` | if the numeric form is wanted, use `(int)d` |
| `enum E { A = 1 }` in an `extern` signature | error — FFI does not accept enums | *(TBD)* |

#### What improves

- `match` over an enum gets real exhaustiveness checking over the variants.
- `derive Equatable` on an enum stops being a no-op.
- `==` on an enum with payloads compares tag **and** payload; today only the
  tag is compared (`Frozen(7) == Frozen(8)` is true). See
  `docs/known_issues.md`.
- Two different enums can no longer be compared or assigned to each other by
  accident.

#### Migration guide (draft)

The bulk of the migration is mechanical: wherever an enum value was assigned
to an `int` or read as one, add an explicit cast. The compiler's
`[[deprecated]]` attribute is not usable here — the old form is not
deprecatable, it is simply an error under the new rules — so the migration is
driven by the error messages.

**Open design decisions** (see `DOCSLOCAIS/plano-linguagem-v2.md`, Fase 4):

- Is `switch` over an enum enabled, or is `switch` deprecated in favour of
  `match`?
- Is arithmetic on an enum allowed at all, or forbidden without an explicit
  cast?
- Is the int→enum cast `(Dia)0` allowed? If not, how does one parse an
  integer coming from I/O into an enum?
- Is `enum E : u8` implemented for real (controlling the representation), or
  rejected with an error? Today it is parsed and silently ignored.
- Are nested enums implemented (the spec promises `Game.Difficulty.Easy`), or
  removed from the spec? Today they are parsed and silently ignored.
- Does `derive Comparable` gain enum-vs-enum ordering?

### Fixed in `1.4.0-dev` — not breaking

The three enum bugs fixed in this cycle were **behaviour changes in the
broken direction**, not intentional semantics:

- The LLVM/IR backend compiled **no** program at all (the `SBType::Int64`
  case was missing from the IR switch). Code that did not compile now does.
- `match` over a rich enum with explicit tag values **crashed the compiler**.
- A rich enum cell was allocated with a fixed 16 bytes in the IR backend,
  overflowing the heap with 2+ payloads.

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
