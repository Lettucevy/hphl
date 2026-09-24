# window - HP-HL Cross-Platform Windowing & Input Library

Official window creation, message pumping, and input handling package for HP-HL applications and games.

## Features

- Native Win32 window creation and message dispatch (zero external C dependencies).
- Abstract cross-platform design ready for Linux (X11/Wayland) and macOS.
- Unified input system: mouse position, delta motion, mouse clicks, and real-time keyboard state.
- Seamless integration with Vulkan surfaces and UI rendering canvas.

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
