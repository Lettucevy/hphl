# imgui - Dear ImGui Bindings for HP-HL (`hphl.imgui`)

Immediate-mode GUI toolkit bindings for HP-HL, powered by Dear ImGui
(docking branch) with **Vulkan 1.3** (default, cross-platform) and
**DirectX 11** (automatic fallback on Windows) backends, plus the
`ImGuiColorTextEdit` code editor widget. This is the UI layer of the
official HP-HL IDE and of visual game-engine tooling.

## Contents

- `ImGui.hphl` — backend init/frame/present (`ImGuiInit`, `ImGuiNewFrame`,
  `ImGuiRender`, `ImGuiPresent`, `ImGuiShutdown`), all core widgets
  (`ImGuiBegin`, `ImGuiButton`, `ImGuiSmallButton`, `ImGuiText`,
  `ImGuiSelectable`, tab bars, menus, popups, tree nodes, style vars/colors),
  input-text slots, RemixIcon helpers (`ICON_PLAY()`, `ICON_FILE_CODE()`,
  ...), the `CodeEditor` class (text, cursor, selection, error markers,
  breakpoints, font scale, autocomplete routing) and async target-process
  profiling (`Hphl_ProcessStart`, `Hphl_ProcessIsRunning`,
  `Hphl_ProcessGetMemKb`, ...).
- `native/` — `cimgui.dll` / `libcimgui.a` build (`build.ps1`) over
  `cimgui/`, `textedit/` and `hphl_imgui_app.cpp` (window subclassing,
  Vulkan/DX11 renderers, folder dialog, font-scale and process helpers).
- `LICENSE_REMIXICON.txt` — RemixIcon font license (icons ship as functional
  UI glyphs inside the product, attribution included; see that file).

## Usage

```hphl
import window;
import imgui;

void Main() {
  Window win = OpenWindow("ImGui App", 1280, 720);
  bool ok = ImGuiInit(win.GetNativeHandle());
  while (!win.ShouldClose() && !ImGuiShouldClose()) {
    win.PollEvents();
    ImGuiNewFrame();
    if (ImGuiBegin("Hello###HelloWin")) {
      ImGuiText("Hello from HP-HL + Dear ImGui!");
      if (ImGuiButton("Click me", 0.0, 0.0)) {
        print("clicked!\n");
      }
    }
    ImGuiEnd();
    ImGuiRender(0.10, 0.11, 0.13, 1.0);
    ImGuiPresent(1);
  }
  ImGuiShutdown();
  win.Close();
}
```

Build with the package on the import path, e.g.
`hphlc --backend llvm -O2 -I packages -I . app.hphl -o app.exe`, with
`HPHL_LIBDIR` including `packages/imgui` so `cimgui.dll` is found at runtime.

## Minimized windows (no "Not Responding")

`Hphl_ImGui_IsMinimized()` (wrapped as `ImGuiIsMinimized()`) reports
`IsIconic()` or zero client area. Two cooperating guards keep a minimized
app responsive:

- **Native:** `VkFrameRender`/`VkFramePresent` skip zero-area targets and use
  bounded waits (100 ms) instead of `UINT64_MAX` on acquire/fence — an
  infinite wait while iconic used to freeze message pumping, which Windows
  reports as "Not Responding". Swapchain rebuild is deferred until the client
  area is nonzero again.
- **HPHL:** skip the whole UI block while minimized but keep pumping
  messages, e.g. in the frame loop:
  ```hphl
  win.PollEvents();
  if (ImGuiIsMinimized()) {
    sleep_ms(10); // sem desenho, sem churn de GC, CPU ~0
  } else {
    ImGuiNewFrame();
    app.Render(win);
    ImGuiRender(0.10, 0.11, 0.13, 1.0);
    ImGuiPresent(1);
  }
  ```
  `WM_CLOSE`/`WM_SIZE` keep flowing through `PollEvents`, so the app closes
  and restores normally (Vulkan swapchain rebuilds on the first valid-size
  frame after restore).

## Performance guidance (60 FPS without memory climb)

Every `string` built per frame lives until the next minor GC, so at 60 FPS
even small labels add up. Follow the pattern proven in `ide/`:

- Resolve `Hphl_RiIcon(...)` / `ICON_*()` **once** (e.g. ViewModel fields) and
  reuse the strings; never call them inside per-item loops.
- Hoist label building out of loops; prefer stable `###id` suffixes over
  `toString(i)` per line when possible, and render only visible/recent rows.
- Prefer `ord(s, i)` (zero allocation) over `char_at(s, i)` (allocates) when
  scanning text.
- See `docs/performance_guide.md` sections 4–5 and `ide/ARCHITECTURE.md`
  section 2.3 for the full checklist and the list-aliasing pitfall
  (`list<T> x = obj.field` frees the field's object at scope end).
