# Skia Interactive Demo (HP-HL)

Interactive 2D vector graphics showcase powered by **Google Skia** and **HP-HL**.

## Features
- **35 Physics Particles**: Bouncing with velocity damping and collision response.
- **Interactive Mouse Attraction**: Left-click to attract particles towards the cursor.
- **Constellation Lines**: Dynamic semi-transparent vector lines connecting nearby nodes.
- **Animated Bézier Curves**: Smooth sinusoidal cubic Bézier waves (`CubicTo`).
- **Neumorphic Card**: Rounded vector card with subpixel antialiased text.
- **Performance**: 60 FPS hardware presentation.

## Building and Running

From the repository root:
```powershell
$env:HPHL_LIBDIR = "C:\Projetos\HPHL\packages\skia"
compiler\bin\hphlc.exe --backend llvm -O2 -I packages examples\showcase\SkiaInteractiveDemo\skia_interactive.hphl -o examples\showcase\SkiaInteractiveDemo\skia_interactive.exe
.\examples\showcase\SkiaInteractiveDemo\skia_interactive.exe
```
