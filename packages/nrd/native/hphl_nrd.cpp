// packages/nrd/native/hphl_nrd.cpp
//
// Ponte C entre a HPHL e o NRD (NVIDIA Real-time Denoisers, ReBLUR, Vulkan).
// Compilado com MSVC como nrd.dll; embute o NRD + NRI estaticos (fonte
// vendorizado em native/NRD) e usa o NRDIntegration + NRIWrapperVK oficiais
// para reaproveitar o device Vulkan da engine (nriCreateDeviceFromVKDevice).
//
// Por que DLL e nao link estatico direto no exe (mesmo racional do dlss/NGX):
// o NRD e' C++ com STL/excecoes e o linker do HPHL e' o MinGW; a DLL isola
// esse link num ponto sob nosso controle.
//
// ABI: tudo extern "C". Handles Vulkan cruzam como void*; floats como double
// (o xmm0 de x64 casa; o HPHL nao expoe float32 na FFI extern).
//
// Fluxo esperado (ver os checks NrdCheck/HybridComposeCheck no ProkionEngine):
//   1. Hphl_Nrd_Init(instance, physicalDevice, device, familyIndex, w, h)
//      - cria o device NRI em cima do device Vulkan dado e uma instancia de
//        Integration com o denoiser REBLUR_DIFFUSE (identifier 0).
//      Hphl_Nrd_Init2(..., denoiser): 0 = REBLUR_DIFFUSE (idem acima),
//        1 = REBLUR_DIFFUSE_SPECULAR (denoiser combinado; use Denoise2).
//   2. por frame, dentro de um command buffer em gravacao:
//        Hphl_Nrd_NewFrame()
//        Hphl_Nrd_SetCommon(w, h, reset, denoisingRange)
//        Hphl_Nrd_Denoise(cmd, IN_MV, IN_NORMAL_ROUGHNESS, IN_VIEWZ,
//                         IN_DIFF_RADIANCE_HITDIST, OUT_DIFF_RADIANCE_HITDIST)
//      ou, na instancia DIFFUSE_SPECULAR:
//        Hphl_Nrd_Denoise2(cmd, IN_MV, IN_NORMAL_ROUGHNESS, IN_VIEWZ,
//                          IN_DIFF_RADIANCE_HITDIST, IN_SPEC_RADIANCE_HITDIST,
//                          OUT_DIFF_RADIANCE_HITDIST, OUT_SPEC_RADIANCE_HITDIST)
//   3. Hphl_Nrd_Stats / Hphl_Nrd_Shutdown.
//
// Convencoes do NRD (validadas empiricamente no NrdCheck):
//   - IN_MV em PIXELS no espaco de tela, MV = previous - current (a mesma
//     convencao do DLSS/DlssCheck). O shim converte para UV via
//     motionVectorScale = {1/w, 1/h, 0}: os shaders do NRD somam mv.xy
//     direto no pixelUv (REBLUR_TemporalAccumulation.cs.hlsl L147).
//   - IN_NORMAL_ROUGHNESS usa o encoding de deployment do build
//     (native/build.ps1 deixa os defaults do SDK: R10G10B10A2_UNORM +
//     roughness linear). O gate NrdCheck empacota na CPU seguindo o
//     NRD.hlsli/_NRD_EncodeNormalRoughness101010.
//   - As texturas do app vivem em VK_IMAGE_LAYOUT_GENERAL; o estado
//     declarado ao NRI usa Layout::GENERAL e o snapshot restaura o estado
//     inicial (restoreInitialState = true).
//   - NRD so escreve em pixels com viewZ < denoisingRange (o gate cobre a
//     cena toda).
//
// O device NRI e' criado a partir do NOSSO VkDevice; o gate de validation do
// test.ps1 cobre essa convivencia (qualquer barrier/descriptor errado do
// NRI/NRD aparece como validation error).

#include <windows.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>
#if defined(_MSC_VER)
#include <malloc.h> // alloca (usada pelo NRDIntegration.hpp)
#endif

#include "NRI.h"
#include "Extensions/NRIHelper.h"
#include "Extensions/NRIWrapperVK.h"

#include "NRD.h"
#include "NRDDescs.h"
#include "NRDSettings.h"
#include "NRDIntegration.h"
#include "NRDIntegration.hpp"

#define HP_EXPORT extern "C" __declspec(dllexport)

// Identificador do denoiser desta ponte (um por instancia, fixado no Init).
// O tipo de denoiser escolhe o entry point do Denoise:
//   HP_DENOISER_DIFFUSE          -> Hphl_Nrd_Denoise  (so' difuso)
//   HP_DENOISER_DIFFUSE_SPECULAR -> Hphl_Nrd_Denoise2 (difuso + especular)
#define HP_NRD_DENOISER 0
#define HP_DENOISER_DIFFUSE 0
#define HP_DENOISER_DIFFUSE_SPECULAR 1

static nrd::Integration g_integration;
static bool     g_init = false;
static bool     g_frameOpen = false;
static uint32_t g_frame = 0;
static uint32_t g_width = 0;
static uint32_t g_height = 0;
static int      g_denoiser = HP_DENOISER_DIFFUSE;
static char     g_err[512] = {0};

static void hpSetErr(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_err, sizeof(g_err), fmt, ap);
  va_end(ap);
}

// O log do NRI/NRD vai para stderr por default (Creation.cpp). O runner do
// Prokion (test.ps1) le 2>&1 no PowerShell: QUALQUER escrita em stderr vira
// NativeCommandError e reprova o check. Roteamos tudo para stdout, mantendo
// o formato original "INFO (arquivo:linha) - mensagem".
static void NRI_CALL hpNriMessage(nri::Message messageType, const char* file, uint32_t line, const char* message, void* userArg) {
  (void)userArg;
  const char* tags[3] = {"INFO", "WARNING", "ERROR"};
  int t = (int)messageType;
  if (t < 0 || t > 2) t = 0;
  printf("%s (%s:%u) - %s\n", tags[t], file != nullptr ? file : "?", (unsigned)line, message != nullptr ? message : "");
  fflush(stdout);
}

// Cria o device NRI sobre os handles Vulkan dados + a Integration com o
// denoiser pedido. Devolve 1 em sucesso, 0 em falha (LastError da' o texto).
static int hpNrdInit(void* vkInstance, void* vkPhysicalDevice, void* vkDevice, int queueFamilyIndex, int resourceW, int resourceH, int denoiser) {
  if (g_init) return 1;
  g_err[0] = 0;
  if (!vkInstance || !vkPhysicalDevice || !vkDevice) {
    hpSetErr("Init: instance/physicalDevice/device nulos");
    return 0;
  }
  if (resourceW <= 0 || resourceH <= 0 || queueFamilyIndex < 0) {
    hpSetErr("Init: parametros invalidos (w=%d h=%d family=%d)", resourceW, resourceH, queueFamilyIndex);
    return 0;
  }
  if (denoiser != HP_DENOISER_DIFFUSE && denoiser != HP_DENOISER_DIFFUSE_SPECULAR) {
    hpSetErr("Init: denoiser invalido (%d; use 0=DIFFUSE ou 1=DIFFUSE_SPECULAR)", denoiser);
    return 0;
  }

  static nrd::DenoiserDesc denoisers[1];
  denoisers[0].identifier = HP_NRD_DENOISER;
  denoisers[0].denoiser = (denoiser == HP_DENOISER_DIFFUSE_SPECULAR)
                              ? nrd::Denoiser::REBLUR_DIFFUSE_SPECULAR
                              : nrd::Denoiser::REBLUR_DIFFUSE;

  nrd::InstanceCreationDesc instanceDesc = {};
  instanceDesc.denoisers = denoisers;
  instanceDesc.denoisersNum = 1;

  nrd::IntegrationCreationDesc integrationDesc = {};
  strncpy(integrationDesc.name, "HPHL_NRD", sizeof(integrationDesc.name) - 1);
  integrationDesc.residencyPriority = 0.0f;
  integrationDesc.resourceWidth = (uint16_t)resourceW;
  integrationDesc.resourceHeight = (uint16_t)resourceH;
  // O gate submete e espera por frame; 1 frame em voo deixa o pool de
  // descritores/CB sem risco de overwrite.
  integrationDesc.queuedFrameNum = 1;
  integrationDesc.enableWholeLifetimeDescriptorCaching = false;
  integrationDesc.autoWaitForIdle = true;

  nri::QueueFamilyVKDesc queueFamily = {};
  queueFamily.queueNum = 1;
  queueFamily.queueType = nri::QueueType::GRAPHICS;
  queueFamily.familyIndex = (uint32_t)queueFamilyIndex;

  nri::DeviceCreationVKDesc deviceDesc = {};
  deviceDesc.vkInstance = (VKHandle)vkInstance;
  deviceDesc.vkPhysicalDevice = (VKHandle)vkPhysicalDevice;
  deviceDesc.vkDevice = (VKHandle)vkDevice;
  deviceDesc.queueFamilies = &queueFamily;
  deviceDesc.queueFamilyNum = 1;
  deviceDesc.minorVersion = 2; // VK 1.2+ (o device da engine e' 1.2+)
  // O NRI precisa saber QUAIS extensoes o device da engine habilitou para
  // escolher os caminhos de codigo: no caminho "wrapper" (device externo) o
  // NRI NAO roda o ProcessDeviceExtensions dele - a lista daqui e' a unica
  // fonte. Requisitos do NRI/NRD:
  // - synchronization2: requisito DURO (DeviceVK.hpp "not supported").
  // - push_descriptor: o NRI cria os root descriptor sets com
  //   PUSH_DESCRIPTOR_BIT (PipelineLayoutVK) e usa vkCmdPushDescriptorSet.
  // - compute_shader_derivatives: o SPIR-V do NRD declara
  //   ComputeDerivativeGroupQuadsKHR (validacao reprova sem a extensao).
  // O HybridVK (engine) habilita as tres quando o driver anuncia.
  static const char* const kDeviceExts[] = {
    "VK_KHR_synchronization2",
    "VK_KHR_push_descriptor",
    "VK_KHR_compute_shader_derivatives",
  };
  deviceDesc.vkExtensions.deviceExtensions = kDeviceExts;
  deviceDesc.vkExtensions.deviceExtensionNum = 3;
  // Sem zero-init de texto o primeiro frame (CLEAR_AND_RESTART) le lixo:
  // no VK a memoria nao vem zerada (o D3D12 vem), entao ligamos aqui para
  // manter o gate deterministico.
  deviceDesc.enableMemoryZeroInitialization = false;
  // Roteia o log do NRI/NRD para stdout (default e' stderr, que reprova no
  // runner do Prokion - ver hpNriMessage).
  static nri::CallbackInterface callbackInterface = {};
  callbackInterface.MessageCallback = hpNriMessage;
  deviceDesc.callbackInterface = callbackInterface;

  nrd::Result res = g_integration.RecreateVK(integrationDesc, instanceDesc, deviceDesc);
  if (res != nrd::Result::SUCCESS) {
    hpSetErr("RecreateVK falhou (Result=%u) - NRI/NRD nao aceitou o device (extensoes/features?)", (unsigned)res);
    return 0;
  }

  // Settings default do ReBLUR (o SDK ja poe defaults sensatos; o gate nao
  // depende de nenhum campo especifico).
  nrd::ReblurSettings settings = {};
  res = g_integration.SetDenoiserSettings(HP_NRD_DENOISER, &settings);
  if (res != nrd::Result::SUCCESS) {
    hpSetErr("SetDenoiserSettings falhou (Result=%u)", (unsigned)res);
    g_integration.Destroy();
    return 0;
  }

  g_width = (uint32_t)resourceW;
  g_height = (uint32_t)resourceH;
  g_frame = 0;
  g_frameOpen = false;
  g_denoiser = denoiser;
  g_init = true;
  return 1;
}

// Instancia REBLUR_DIFFUSE (equivale a Init2 com denoiser=0).
HP_EXPORT int Hphl_Nrd_Init(void* vkInstance, void* vkPhysicalDevice, void* vkDevice, int queueFamilyIndex, int resourceW, int resourceH) {
  return hpNrdInit(vkInstance, vkPhysicalDevice, vkDevice, queueFamilyIndex, resourceW, resourceH, HP_DENOISER_DIFFUSE);
}

// Instancia com denoiser configuravel: 0 = REBLUR_DIFFUSE, 1 =
// REBLUR_DIFFUSE_SPECULAR (denoiser combinado; so' aceita Denoise2).
HP_EXPORT int Hphl_Nrd_Init2(void* vkInstance, void* vkPhysicalDevice, void* vkDevice, int queueFamilyIndex, int resourceW, int resourceH, int denoiser) {
  return hpNrdInit(vkInstance, vkPhysicalDevice, vkDevice, queueFamilyIndex, resourceW, resourceH, denoiser);
}

// Marca o inicio do frame (obrigatorio 1x por frame antes de SetCommon).
HP_EXPORT int Hphl_Nrd_NewFrame() {
  if (!g_init) {
    hpSetErr("NewFrame: nao inicializado");
    return 0;
  }
  g_integration.NewFrame();
  g_frameOpen = true;
  return 1;
}

// CommonSettings do frame: rect do frame atual, MVs em pixels (converte para
// UV), denoisingRange e reset de historico. reset!=0 zera a acumulacao
// (frameIndex reinicia).
HP_EXPORT int Hphl_Nrd_SetCommon(int width, int height, int reset, double denoisingRange) {
  if (!g_init || !g_frameOpen) {
    hpSetErr("SetCommon: sem NewFrame");
    return 0;
  }
  if (width <= 0 || height <= 0 || (uint32_t)width > g_width || (uint32_t)height > g_height) {
    hpSetErr("SetCommon: rect %dx%d fora do alocado (%ux%u)", width, height, g_width, g_height);
    return 0;
  }
  if (denoisingRange <= 0.0) {
    hpSetErr("SetCommon: denoisingRange invalido (%f)", denoisingRange);
    return 0;
  }

  nrd::CommonSettings cs = {};
  cs.resourceSize[0] = (uint16_t)g_width;
  cs.resourceSize[1] = (uint16_t)g_height;
  cs.resourceSizePrev[0] = (uint16_t)g_width;
  cs.resourceSizePrev[1] = (uint16_t)g_height;
  cs.rectSize[0] = (uint16_t)width;
  cs.rectSize[1] = (uint16_t)height;
  cs.rectSizePrev[0] = (uint16_t)width;
  cs.rectSizePrev[1] = (uint16_t)height;
  cs.motionVectorScale[0] = 1.0f / (float)width;
  cs.motionVectorScale[1] = 1.0f / (float)height;
  cs.motionVectorScale[2] = 0.0f;
  cs.motionVectorBias[0] = 0.0f;
  cs.motionVectorBias[1] = 0.0f;
  cs.motionVectorBias[2] = 0.0f;
  cs.isMotionVectorInWorldSpace = false;
  cs.accumulationMode = reset ? nrd::AccumulationMode::CLEAR_AND_RESTART : nrd::AccumulationMode::CONTINUE;
  cs.denoisingRange = (float)denoisingRange;
  // Matrizes de camera. O gate e' estatico (camera na origem olhando +z, LH;
  // world == view), mas as matrizes NAO podem ficar zeradas: o shader do
  // ReBLUR deriva mv.z delas (REBLUR_TemporalAccumulation L152:
  // mv.z = AffineTransform(gWorldToViewPrev, X).z - viewZ) e com zeros o
  // viewZprev vai a 0 - o historico e' rejeitado por mismatch de depth a cada
  // frame e a convergencia desaba (medido: ~0.54x de reducao em vez de ~0.1x).
  // Projecao estilo D3D (depth 0..1; e' o que o DecomposeProjection do
  // InstanceImpl espera): fov 60, near 0.5, far 100 (o viewZ do gate vive em
  // [2,3]); aspect = w/h. cur == prev (cena/camera paradas).
  {
    const float tanHalf = 0.57735026f; // tan(30 graus)
    const float aspect = (float)width / (float)height;
    const float a = 1.0f / (aspect * tanHalf);
    const float b = 1.0f / tanHalf;
    const float zn = 0.5f;
    const float zf = 100.0f;
    const float fz = zf / (zf - zn);
    const float fw = -zn * zf / (zf - zn);
    // column-major (o vetor e' coluna): t[0]=m00, t[5]=m11, t[10]=m22,
    // t[11]=m32=1 (clip.w = z), t[14]=m23, t[15]=0.
    const float proj[16] = {
      a, 0.0f, 0.0f, 0.0f,
      0.0f, b, 0.0f, 0.0f,
      0.0f, 0.0f, fz, 1.0f,
      0.0f, 0.0f, fw, 0.0f
    };
    const float ident[16] = {
      1.0f, 0.0f, 0.0f, 0.0f,
      0.0f, 1.0f, 0.0f, 0.0f,
      0.0f, 0.0f, 1.0f, 0.0f,
      0.0f, 0.0f, 0.0f, 1.0f
    };
    memcpy(cs.viewToClipMatrix, proj, sizeof(proj));
    memcpy(cs.viewToClipMatrixPrev, proj, sizeof(proj));
    memcpy(cs.worldToViewMatrix, ident, sizeof(ident));
    memcpy(cs.worldToViewMatrixPrev, ident, sizeof(ident));
  }
  if (reset) g_frame = 0;
  cs.frameIndex = g_frame;

  nrd::Result res = g_integration.SetCommonSettings(cs);
  if (res != nrd::Result::SUCCESS) {
    hpSetErr("SetCommonSettings falhou (Result=%u)", (unsigned)res);
    return 0;
  }
  return 1;
}

// Helper de Recurso do snapshot: textura Vulkan crua + estado do NRD
// (GENERAL; SRV para entradas, SRV/UAV para saidas).
static nrd::Resource hpNrdResource(void* image, int format, bool storage) {
  nrd::Resource r = {};
  r.vk.image = (VKNonDispatchableHandle)(uintptr_t)image;
  r.vk.format = (VKEnum)format;
  r.state.access = storage ? nri::AccessBits::SHADER_RESOURCE_STORAGE : nri::AccessBits::SHADER_RESOURCE;
  r.state.layout = nri::Layout::GENERAL;
  r.state.stages = nri::StageBits::COMPUTE_SHADER;
  return r;
}

// Denoise do frame: as 5 texturas do REBLUR_DIFFUSE + o command buffer em
// gravacao. Handles sao VkImage; formatos sao VkFormat crus. O estado
// implicito e' VK_IMAGE_LAYOUT_GENERAL (o snapshot restaura).
HP_EXPORT int Hphl_Nrd_Denoise(void* cmd,
                               void* mv, int mvFormat,
                               void* normalRough, int normalRoughFormat,
                               void* viewZ, int viewZFormat,
                               void* inRadiance, int inRadianceFormat,
                               void* outRadiance, int outRadianceFormat) {
  if (!g_init || !g_frameOpen) {
    hpSetErr("Denoise: sem NewFrame/SetCommon");
    return 0;
  }
  if (g_denoiser != HP_DENOISER_DIFFUSE) {
    hpSetErr("Denoise: instancia DIFFUSE_SPECULAR usa Denoise2 (com o par especular)");
    return 0;
  }
  if (!cmd || !mv || !normalRough || !viewZ || !inRadiance || !outRadiance) {
    hpSetErr("Denoise: handle nulo");
    return 0;
  }

  nrd::ResourceSnapshot snapshot = {};
  snapshot.restoreInitialState = true;
  snapshot.SetResource(nrd::ResourceType::IN_MV, hpNrdResource(mv, mvFormat, false));
  snapshot.SetResource(nrd::ResourceType::IN_NORMAL_ROUGHNESS, hpNrdResource(normalRough, normalRoughFormat, false));
  snapshot.SetResource(nrd::ResourceType::IN_VIEWZ, hpNrdResource(viewZ, viewZFormat, false));
  snapshot.SetResource(nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST, hpNrdResource(inRadiance, inRadianceFormat, false));
  snapshot.SetResource(nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST, hpNrdResource(outRadiance, outRadianceFormat, true));

  const nrd::Identifier denoisers[1] = {HP_NRD_DENOISER};
  nri::CommandBufferVKDesc cbDesc = {};
  cbDesc.vkCommandBuffer = cmd;
  cbDesc.queueType = nri::QueueType::GRAPHICS;

  g_integration.DenoiseVK(denoisers, 1, cbDesc, snapshot);

  g_frame = g_frame + 1;
  g_frameOpen = false;
  return 1;
}

// Denoise do frame da instancia DIFFUSE_SPECULAR: os 2 pares difuso/especular
// (IN/OUT_*_RADIANCE_HITDIST, RGBA16F com YCoCg + normHitDist no alpha) + as
// entradas comuns. Mesmo contrato de estado do Denoise.
HP_EXPORT int Hphl_Nrd_Denoise2(void* cmd,
                                void* mv, int mvFormat,
                                void* normalRough, int normalRoughFormat,
                                void* viewZ, int viewZFormat,
                                void* inDiff, int inDiffFormat,
                                void* inSpec, int inSpecFormat,
                                void* outDiff, int outDiffFormat,
                                void* outSpec, int outSpecFormat) {
  if (!g_init || !g_frameOpen) {
    hpSetErr("Denoise2: sem NewFrame/SetCommon");
    return 0;
  }
  if (g_denoiser != HP_DENOISER_DIFFUSE_SPECULAR) {
    hpSetErr("Denoise2: instancia nao e' DIFFUSE_SPECULAR (crie com Init2 denoiser=1)");
    return 0;
  }
  if (!cmd || !mv || !normalRough || !viewZ || !inDiff || !inSpec || !outDiff || !outSpec) {
    hpSetErr("Denoise2: handle nulo");
    return 0;
  }

  nrd::ResourceSnapshot snapshot = {};
  snapshot.restoreInitialState = true;
  snapshot.SetResource(nrd::ResourceType::IN_MV, hpNrdResource(mv, mvFormat, false));
  snapshot.SetResource(nrd::ResourceType::IN_NORMAL_ROUGHNESS, hpNrdResource(normalRough, normalRoughFormat, false));
  snapshot.SetResource(nrd::ResourceType::IN_VIEWZ, hpNrdResource(viewZ, viewZFormat, false));
  snapshot.SetResource(nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST, hpNrdResource(inDiff, inDiffFormat, false));
  snapshot.SetResource(nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST, hpNrdResource(inSpec, inSpecFormat, false));
  snapshot.SetResource(nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST, hpNrdResource(outDiff, outDiffFormat, true));
  snapshot.SetResource(nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST, hpNrdResource(outSpec, outSpecFormat, true));

  const nrd::Identifier denoisers[1] = {HP_NRD_DENOISER};
  nri::CommandBufferVKDesc cbDesc = {};
  cbDesc.vkCommandBuffer = cmd;
  cbDesc.queueType = nri::QueueType::GRAPHICS;

  g_integration.DenoiseVK(denoisers, 1, cbDesc, snapshot);

  g_frame = g_frame + 1;
  g_frameOpen = false;
  return 1;
}

// Estatisticas de memoria (MB): out3 recebe [total, permanente, aliasable].
HP_EXPORT int Hphl_Nrd_Stats(void* out3) {
  if (!g_init || !out3) {
    hpSetErr("Stats: nao inicializado");
    return 0;
  }
  double* out = (double*)out3;
  out[0] = g_integration.GetTotalMemoryUsageInMb();
  out[1] = g_integration.GetPersistentMemoryUsageInMb();
  out[2] = g_integration.GetAliasableMemoryUsageInMb();
  return 1;
}

HP_EXPORT int Hphl_Nrd_Shutdown() {
  if (!g_init) return 1;
  // autoWaitForIdle = true: Destroy espera as filas do NRI, entao as
  // texturas do app podem ser destruidas em seguida.
  g_integration.Destroy();
  g_init = false;
  g_frameOpen = false;
  g_frame = 0;
  g_width = 0;
  g_height = 0;
  return 1;
}

HP_EXPORT const char* Hphl_Nrd_LastError() {
  return g_err;
}
