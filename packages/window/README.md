# window - HP-HL Cross-Platform Windowing & Input Library

Official window creation, message pumping, and input handling package for HP-HL applications and games.

## Features

- Native Win32 window creation and message dispatch (zero external C dependencies).
- Abstract cross-platform design ready for Linux (X11/Wayland) and macOS.
- Unified input system: mouse position, delta motion, mouse clicks, mouse-wheel
  (`input.scrollDelta`, consumed per frame), and real-time keyboard state
  (`input.pressedKeys`, `IsKeyDown`).
- Seamless integration with Vulkan surfaces and UI rendering canvas.

## Notes

- `PollEvents()` pumps `WM_SIZE` (live resize), `WM_MOUSEWHEEL` (into
  `scrollDelta`) and `WM_CLOSE` every frame; read `win.width`/`win.height`
  after polling to resize framebuffers.
- Window icon: `Win32CreateWindow` applies the exe's embedded icon group
  (id 1, via the `exe_icon()` builtin) as class `hIcon` plus `WM_SETICON`
  big/small, so title bar, taskbar and Alt+Tab show it. Without an embedded
  icon it falls back to the Windows default with no behavior change. To
  stamp an icon into any hphlc-built exe, see `ide/addicon.c`.
- For 60 FPS apps, avoid building strings per frame from input state; see
  `docs/performance_guide.md` sections 4–5.

## Usage

```hphl
import window;

void Main() {
  Window win = OpenWindow("Prokion Game Window", 1280, 720);
  while (!win.ShouldClose()) {
    win.PollEvents();
    if (win.input.IsKeyDown(KEY_SPACE())) {
      print("Space pressed!\n");
    }
  }
  win.Close();
}
```
