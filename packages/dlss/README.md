# dlss - NVIDIA DLSS Super Resolution Bindings for HP-HL (`dlss`)

Temporal super-resolution (upscaling) bindings for HP-HL, powered by the
NVIDIA NGX SDK (**DLSS Super Resolution**, Vulkan). This is the upscaling
layer of the Prokion Engine hybrid renderer (Phase 8). Frame Generation is
out of scope: the reference target is the RTX 3050 6GB class, where DLSS SR
is supported.

## Contents

- `Dlss.hphl` — `Hphl_Dlss_*` bindings (init/available/query-optimal/
  scratch/create/eval/release/shutdown), the `DLSS_QUALITY_*` preset
  constants and the `DLSS_FLAG_*` feature bitmask (HDR, depth inverted,
  motion-vector options, sharpening, auto-exposure).
- `native/` — `dlss.dll` + `dlss.lib`/`libdlss.a` build (`native/build.ps1`,
  MSVC over `sdk/`), with `native/hphl_dlss.cpp` as the C ABI bridge, and
  `native/sdk/` vendoring the NGX headers (`nvsdk_ngx*.h`) plus
  `nvsdk_ngx_s.lib`/`nvsdk_ngx_d.lib` and the NVIDIA RTX SDKs LICENSE.
- `nvngx_dlss.dll` — the NGX DLSS runtime (310.9.1). It must sit next to
  the executable; NGX loads it at `NVSDK_NGX_VULKAN_Init` time.

## Why a DLL and not a static link

`nvsdk_ngx_s.lib` is an MSVC `/MT` archive that references Microsoft CRT/STL
symbols (`__security_cookie`, strsafe, ...). The HPHL linker is gcc/MinGW and
does not carry those symbols, so the bridge is compiled with MSVC into
`dlss.dll` (see `native/build.ps1`) and the HPHL side consumes it through an
import library — the same shape as the `imgui` package.

## Runtime requirements

- Vulkan device with `VK_NVX_binary_import` enabled **before** `vkCreateDevice`
  (set `VulkanContext.extraDeviceExtCount`/`extraDeviceExts`).
- `nvngx_dlss.dll` and `dlss.dll` next to the executable.
- Development mode: the bridge uses an arbitrary AppId (`0x50524B31` /
  "PRK1") without NVIDIA registration; NGX logs `nvngx_dlss.dll` discovery
  to the current directory.

## Usage

```hphl
import vulkan;
import dlss.Dlss;

void Main() {
  VulkanContext vk = new VulkanContext();
  vk.extraDeviceExtCount = 1;
  vk.extraDeviceExts = mem_alloc(8);
  mem_poke_ptr(vk.extraDeviceExts, 0, "VK_NVX_binary_import");
  if (!vk.Init(null, "My App")) { return; }

  if (Hphl_Dlss_Init(vk.instance, vk.physicalDevice, vk.device) == 1) {
    // Hphl_Dlss_Available() == 1 no hardware suportado.
    // Hphl_Dlss_QueryOptimal(targetW, targetH, DLSS_QUALITY_MAXPERF(), out);
    // Hphl_Dlss_CreateFeature(cmd, renderW, renderH, targetW, targetH, quality, flags);
    // Hphl_Dlss_Eval(cmd, ...) por frame; por fim ReleaseFeature + Shutdown.
  }
}
```

The gate is `DlssCheck` in the Prokion Engine
(`engine/render/DlssCheck.hphl`): a CPU-rasterized scene uploaded into real
`VkImage`s (color RGBA16F, depth D32F reversed-Z, motion RG16F), 8 evaluated
frames with Halton jitter and camera pan, then correlation/sharpness/
alignment asserts against a full-resolution CPU reference.
