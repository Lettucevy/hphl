# vulkan - HP-HL Vulkan 1.3 Graphics Library

Cross-platform modern Vulkan 1.3 low-level API bindings and graphics context management for HP-HL applications and games.

## Features

- Complete Vulkan 1.3 standard API bindings (`vulkan-1.dll` / `libvulkan.so`).
- Automated struct builders with exact memory layouts (`VkMem`).
- High-level `VulkanContext` bootstrap abstraction: instance creation, physical device selection, logical device & queue setup, command pool & buffer provisioning.
- Seamless integration with `window` for Win32/X11 surface creation.

## Usage

```hphl
import window;
import vulkan;

void Main() {
  Window win = OpenWindow("Vulkan Application", 1280, 720);
  VulkanContext vk = CreateVulkanContext(win.GetNativeHandle(), "MyApp");
  if (vk != null) {
    print("Vulkan initialized successfully!\n");
    vk.Destroy();
  }
  win.Close();
}
```
