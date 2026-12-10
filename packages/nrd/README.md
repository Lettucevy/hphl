# nrd - NVIDIA Real-time Denoisers (ReBLUR) Bindings for HP-HL (`nrd`)

Spatiotemporal denoising bindings for HP-HL, powered by the NVIDIA RTX NRD
SDK (**ReBLUR**, Vulkan). This is the denoising layer of the Prokion Engine
hybrid renderer (Phase 8), pairing with the `dlss` package (Super Resolution)
in the F8.3 composition.

## Contents

- `Nrd.hphl` — `Hphl_Nrd_*` bindings (init/new-frame/set-common/denoise/
  stats/shutdown). `Init` creates the `REBLUR_DIFFUSE` denoiser; `Init2`
  takes the denoiser id (0 = `REBLUR_DIFFUSE`, 1 =
  `REBLUR_DIFFUSE_SPECULAR`, which denoises the diffuse+specular pair in one
  pass through `Denoise2`).
- `nrd.dll` + `nrd.lib`/`libnrd.a` — the built bridge. `nrd.dll` must sit
  next to the executable; it embeds NRD and NRI statically.
- `native/` — build of the bridge: `native/hphl_nrd.cpp` (C ABI, MSVC),
  `native/build.ps1`, and `native/NRD/` vendoring the NRD SDK source
  (v4.18.0; shaders embedded as SPIR-V by the NRD build).

## Why a DLL and not a static link

NRD is C++ (STL, exceptions) and the HPHL linker is gcc/MinGW; the bridge is
compiled with MSVC `/MT` into `nrd.dll` (the same shape as `dlss`/`imgui`),
and HPHL consumes it through the import library.

## Runtime requirements

- The engine's own Vulkan device, handed to NRI via
  `nriCreateDeviceFromVKDevice` (no extra instance).
- The device must have these enabled (the `HybridVK` enables each one when
  the driver advertises it; the bridge declares them to NRI, which cannot
  discover them on the external-device path):
  - `VK_KHR_synchronization2` — hard NRI requirement;
  - `VK_KHR_push_descriptor` — NRI creates its root descriptor sets with
    `PUSH_DESCRIPTOR_BIT` and uses `vkCmdPushDescriptorSet`;
  - `VK_KHR_compute_shader_derivatives` (+ `computeDerivativeGroupQuads`
    feature) — the NRD SPIR-V declares `ComputeDerivativeGroupQuadsKHR`.
- GPU compute queue; textures in `VK_IMAGE_LAYOUT_GENERAL` (the integration
  transitions them and restores the initial state after each denoise).
- The bridge routes NRI/NRD log messages to **stdout** (the default is
  stderr, which the Prokion runner wraps as `NativeCommandError`).

## Bridge contract (what the shim assumes)

- `Hphl_Nrd_SetCommon` fills `CommonSettings`: identity `worldToView`,
  a D3D-style (`depth 0..1`) LH perspective `viewToClip`, `cur == prev`
  (static camera), `motionVectorScale = {1/w, 1/h, 0}`. The matrices must
  not be left zeroed: the ReBLUR temporal pass derives `mv.z` from them; with
  zero matrices `viewZprev` collapses to 0 and the whole history is rejected
  every frame (measured: ~0.54x noise reduction instead of ~0.10x).
- Motion vectors are in **pixels**, `MV = previous - current`
  (`isMotionVectorInWorldSpace = false`); the shader adds `mv.xy` directly to
  the pixel UV.
- Normal/roughness use the build's deployment encodings
  (`NRD_NORMAL_ENCODING=2` → `A2B10G10R10_UNORM_PACK32`,
  `NRD_ROUGHNESS_ENCODING=1` → linear); radiance is YCoCg with
  `normHitDist` in alpha (the official front-end packing).
- Accumulation: `CONTINUE`, with `CLEAR_AND_RESTART` on the first frame;
  `enableMemoryZeroInitialization = true` keeps the first frame deterministic
  on Vulkan (memory is not zeroed by default, unlike D3D12).
- `queuedFrameNum = 1` and `autoWaitForIdle = true`: the caller submits and
  waits per frame (the denoise only *records* into the provided command
  buffer).

## Rebuilding the bridge

`native/build.ps1` needs MSVC, CMake 3.30+ and network access on the first
run (the NRD CMake fetches ShaderMake/MathLib/NRI/DXC via FetchContent from
the vendored source in `native/NRD/`). It builds NRD+NRI as static `/MT`
libraries with SPIR-V shaders embedded, then compiles `native/hphl_nrd.cpp`
into `nrd.dll` and produces `nrd.dll`, `nrd.lib` and `libnrd.a` in the
package root.

## Usage

```hphl
import vulkan;
import nrd.Nrd;

void Main() {
  // ... HybridVK com o device Vulkan da engine ...
  if (Hphl_Nrd_Init(vk.instance, vk.physicalDevice, hy.device, hy.qfamGfx, RW, RH) == 1) {
    // por frame, com um command buffer gravando:
    //   Hphl_Nrd_NewFrame();
    //   Hphl_Nrd_SetCommon(RW, RH, reset, 100.0);
    //   Hphl_Nrd_Denoise(cmd, mv, 83, nr, 64, viewZ, 100, inRad, 97, outRad, 97);
    Hphl_Nrd_Shutdown();
  }
  // Variante difuso+especular (composicao da F8.3):
  if (Hphl_Nrd_Init2(vk.instance, vk.physicalDevice, hy.device, hy.qfamGfx, RW, RH, 1) == 1) {
    //   Hphl_Nrd_NewFrame();
    //   Hphl_Nrd_SetCommon(RW, RH, reset, 100.0);
    //   Hphl_Nrd_Denoise2(cmd, mv, 83, nr, 64, viewZ, 100,
    //                     inDiff, 97, inSpec, 97, outDiff, 97, outSpec, 97);
    Hphl_Nrd_Shutdown();
  }
}
```

The gates are `NrdCheck` in the Prokion Engine
(`engine/render/NrdCheck.hphl`): a CPU-rasterized scene with per-frame white
noise is uploaded into real `VkImage`s (MV RG16F, normal/roughness
R10G10B10A2, viewZ R32F, radiance YCoCg RGBA16F) and denoised over 48 frames;
the asserts cover temporal accumulation vs frame 0, noise reduction vs the raw
input (~94x), per-region energy, edge preservation (contrast + transition
width), occlusion range and convergence stability. Runs under the Vulkan
validation layers (with synchronization validation) in the gate. The
`HybridComposeCheck` (F8.3) drives the `REBLUR_DIFFUSE_SPECULAR` path inside
the hybrid composition chain (fusion → denoise → remodulation).
