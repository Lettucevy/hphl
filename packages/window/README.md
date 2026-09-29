# window - HP-HL Cross-Platform Windowing & Input Library

Official window creation, event pumping, and input handling package for HP-HL
applications and games.

## Features

- GLFW 3.4 as the windowing backend, vendored as a static library
  (`libglfw3.a`, zlib) — no external install for the end user.
- Real cross-platform: Windows, Linux (X11/Wayland) and macOS, with correct
  DPI awareness, resize events, and cursor capture handled by GLFW.
- Vulkan-oriented: the window is created with `GLFW_CLIENT_API = Vulkan`, so
  no OpenGL context is dragged in. `GetNativeHandle()` returns the `HWND`
  (Windows) used by `VkContext` to build the surface.
- Unified input: mouse position, delta motion, mouse clicks, and real-time
  keyboard state (`IsKeyDown` reads GLFW directly — it is state-based, so
  there is no key-state table to fall out of sync).
- Headless fallback: where no windowing platform is available (CI, sandbox,
  container), `glfwCreateWindow` fails and the window runs headless —
  `PollEvents` is a no-op and `headless` is true — so headless tests still run
  instead of crashing.

## Key codes

`KEY_*()` now returns **GLFW** key codes (USB HID), not Win32 virtual-keys.
Letters and digits are identical to the old values (`KEY_W` is still 87), so
most code keeps working. Special keys differ — e.g. `KEY_ESCAPE` is now 256
instead of 27. See `Input.hphl` for the full table.

## Notes

- `PollEvents()` reports live resize; read `win.width`/`win.height` after
  polling to resize framebuffers.
- `glfwGetMouseWheelDelta` does not exist in GLFW (scroll arrives via a
  callback, and HP-HL has no function-pointer type yet), so
  `input.scrollDelta` is always 0. Affects only scroll-based zoom.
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
