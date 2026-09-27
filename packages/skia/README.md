# skia - Google Skia 2D Vector Graphics for HP-HL

Hardware-accelerated 2D vector canvas for HP-HL, powered by Google Skia
(`hphl_skia.dll` + `libSkiaSharp.dll`): subpixel anti-aliased shapes, linear
and radial gradients, Bézier paths, matrix transforms and crisp text. This is
the layer for elegant user-facing apps (the Flutter/Avalonia-style
counterpart to the `imgui` dev-tools layer).

## Contents

- `Skia.hphl` — FFI bindings (`Hphl_Skia_*`) plus high-level classes:
  `SkiaCanvas` (`Clear`, `DrawCircle`, `DrawRect`, `DrawRoundRect`,
  `DrawLine`, `DrawText`, `DrawPath`, `Translate`/`Rotate`/`Scale`,
  `Save`/`Restore`), `SkiaPaint` (ARGB color, anti-aliasing, fill/stroke,
  linear and radial gradients) and `SkiaPath` (`MoveTo`, `LineTo`, `QuadTo`,
  `CubicTo`, `Close`).
- `lib.hphl` — package entry re-exporting the canvas API.
- `package.hpkg` — package manifest (`skia` 1.0.0).

## Usage

See the runnable showcase at `examples/showcase/SkiaInteractiveDemo`
(35-particle physics constellation with gravitational attractor, animated
Bézier waves and a neumorphic card at 60 FPS):

```powershell
.\examples\showcase\SkiaInteractiveDemo\skia_interactive.exe
```

```hphl
import window;
import skia;

void Main() {
  Window win = OpenWindow("Skia Demo", 800, 600);
  // Init canvas on win.GetNativeHandle(), create SkiaPaint/SkiaPath,
  // draw shapes per frame and present. See Skia.hphl and the showcase
  // source for the full loop.
  win.Close();
}
```

## Choosing a UI layer

- `imgui` — immediate-mode dev tools: IDE, inspectors, level editors,
  profilers (docking, tabs, trees out of the box; Vulkan/DX11).
- `skia` — elegant vector apps: custom widgets, animations, rounded
  corners, gradients, rich typography.
- `ui` (`hphl.ui`) — dependency-free lightweight 2D primitives
  (`DrawList`, `Font`, `Style`, `Controls`, `Containers`, `Renderer`).
