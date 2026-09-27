# ui - HP-HL Official UI Framework (`hphl.ui`)

The official, cross-platform, general-purpose immediate & retained mode 2D GUI library for the HP-HL programming language. Designed to power both desktop applications (such as the official HP-HL IDE) and game engine editors (such as Prokion Engine).

## Relationship to `imgui` and `skia`

- `ui` — dependency-free 2D primitives, best for ultra-light overlays and
  software-rendered tooling with zero native DLLs.
- `imgui` — full immediate-mode toolkit (Dear ImGui + Vulkan 1.3/DX11 +
  `ImGuiColorTextEdit`): docking, tabs, trees, code editor. Powers the HP-HL
  IDE and engine editors. See `packages/imgui/README.md`.
- `skia` — GPU vector canvas for elegant apps (gradients, Bézier paths, rich
  text). See `packages/skia/README.md` and
  `examples/showcase/SkiaInteractiveDemo`.

## Architecture

- **`DrawList`**: High-performance 2D geometry generation (vertex buffers with standard `[x, y, u, v, col]` layout, index buffers).
- **`Font`**: Crisp, zero-dependency ASCII bitmap typography with scalable glyphs.
- **`Style`**: Professional modern dark and light themes with customizable palettes and spacing.
- **`Context`**: UI state manager tracking mouse events, hot/active widget interaction, layout cursor, and IDs.
- **`Controls`**: Interactive widgets: `Button`, `Label`, `Checkbox`, `SliderFloat`, `ProgressBar`, `Separator`, `SameLine`.
- **`Containers`**: `BeginWindow` / `EndWindow`, `BeginPanel` / `EndPanel`, `BeginMenuBar` / `EndMenuBar`, `MenuItem`, `DockSpace`.
- **`Renderer`**: Dual-backend support: software canvas presentation and GPU vertex/index buffer output for Vulkan.

## Usage

```hphl
import window;
import ui;

void Main() {
  Window win = OpenWindow("HP-HL Application", 800, 600);
  UIContext ui = CreateUIContext();
  UIRenderer renderer = CreateUIRenderer(800, 600);

  bool check = true;
  double speed = 1.5;

  while (!win.ShouldClose()) {
    win.PollEvents();
    ui.BeginFrame(win.input.mouseX, win.input.mouseY, win.input.mouseLeft);

    BeginWindow(ui, "Inspector", 20.0, 20.0, 300.0, 250.0);
    Label(ui, "Welcome to HP-HL UI!");
    Separator(ui);
    check = Checkbox(ui, "Enable Shadow Mapping", check);
    speed = SliderFloat(ui, "Camera Speed", speed, 0.1, 10.0, 140.0);
    if (Button(ui, "Apply Changes", 120.0, 24.0)) {
      print("Applied!\n");
    }
    EndWindow(ui);

    ui.EndFrame();
    renderer.Clear(ui.style.windowBg);
    renderer.RenderDrawList(ui.drawList);
    renderer.PresentToWindow(win.GetNativeHandle());
  }

  win.Close();
}
```
