# system - HP-HL Cross-Platform System & Path Library

Standard cross-platform OS detection and path manipulation for HP-HL,
backed by compiler builtins (`os_name`, `path_sep`, `path_normalize`,
`path_join`, `path_dir`, `path_base`, `path_ext`, `path_is_abs`) so the
same code works on Windows, Linux and macOS.

## Contents

- `System.hphl` — `Path` helpers (`Separator`, `Join`, `Normalize`,
  `Directory`, `FileName`, `Extension`, `IsAbsolute`) and `System` helpers
  (`OsName`, `IsWindows`, `IsLinux`, `IsMac`, `GetEnv`, `SetEnv`, `Sleep`,
  `Exit`).
- `lib.hphl` — package entry re-exporting `system.System`.
- `package.hpkg` — package manifest (`system` 1.0.0, no dependencies).

## Usage

```hphl
import system;

void Main() {
  string dir = Path.Join("projects", "my_app");
  string main = Path.Join(dir, "main.hphl");
  print("OS: " + System.OsName() + " sep: " + Path.Separator() + "\n");
  print("Entry: " + Path.Normalize(main) + "\n");
  if (System.IsWindows()) {
    print("Running on Windows\n");
  }
}
```

Prefer `Path.Join` / `Path.Normalize` over hardcoded `"\\"` or `"/"`
concatenation so project code (IDE, engine, tools) stays portable. The
IDE uses this package throughout (`FileService`, `IdeViewModel`,
`TemplateService`) instead of manual slash handling.
