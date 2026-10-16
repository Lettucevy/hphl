// packages/dlss/native/hphl_dlss.cpp
//
// Ponte C entre a HPHL e o NGX (NVIDIA DLSS Super Resolution, Vulkan).
// Compilado com g++ ucrt64 (MinGW-w64) como dlss.dll; consome o
// nvsdk_ngx_s.lib do SDK vendorizado (native/sdk) e, em runtime, deixa o
// NGX carregar nvngx_dlss.dll do lado do executavel (dev mode: o AppId
// abaixo nao e registrado na NVIDIA, e o NGX aceita e loga em ./).
//
// Por que DLL e nao link estatico direto no exe: o nvsdk_ngx_s.lib e um
// archive MSVC (/MT) com objetos que referenciam o CRT da Microsoft
// (__security_cookie e companhia). Compilar para uma DLL isola esse link
// num ponto sob nosso controle, sem sujar o linker do HPHL (que e' o
// gcc/MinGW e nao tem esses simbolos).
//
// ABI: tudo extern "C". Handles Vulkan cruzam como void*; floats como
// double (o xmm0 de x64 casa; o HPHL nao expoe float32 na FFI extern).
//
// Fluxo esperado (ver o check DlssCheck no ProkionEngine):
//   1. Hphl_Dlss_Init(instance, physicalDevice, device) — device precisa
//      ter VK_NVX_binary_import habilitada.
//   2. Hphl_Dlss_QueryOptimal(...) — sizing por preset (gera o render W/H).
//   3. Hphl_Dlss_CreateFeature(cmd, ...) — dentro de um command buffer em
//      gravacao; submeter depois.
//   4. Hphl_Dlss_Eval(cmd, ...) por frame — mesmas regras de cmd buffer.
//   5. Hphl_Dlss_ReleaseFeature() + Hphl_Dlss_Shutdown().

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdlib.h>

#include <vulkan/vulkan.h>

#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers.h>
#include <nvsdk_ngx_vk.h>
#include <nvsdk_ngx_helpers_vk.h>

#if defined(_MSC_VER)
#define HP_EXPORT extern "C" __declspec(dllexport)
#else
#define HP_EXPORT extern "C" __attribute__((dllexport))
#endif

// AppId arbitrario ("PRK1"): sem registro -> development mode.
#define HP_DLSS_APPID 0x50524B31ULL

// Declaracoes antecipadas (Hphl_Dlss_Init chama Shutdown no caminho de erro).
HP_EXPORT void Hphl_Dlss_ReleaseFeature();
HP_EXPORT void Hphl_Dlss_Shutdown();

static NVSDK_NGX_Parameter* g_params = nullptr;
static NVSDK_NGX_Handle*    g_feature = nullptr;
static bool   g_ngxInit = false;
static bool   g_dlssAvail = false;
static char   g_err[512] = {0};

static void hpSetErr(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_err, sizeof(g_err), fmt, ap);
  va_end(ap);
}

static const char* hpNarrowW(const wchar_t* w) {
  static char buf[512];
  if (!w) {
    buf[0] = 0;
    return buf;
  }
  size_t n = wcstombs(buf, w, sizeof(buf) - 1);
  if (n == (size_t)-1) {
    buf[0] = 0;
  } else {
    buf[n] = 0;
  }
  return buf;
}

// Inicializa o NGX no device dado. Devolve 1 em sucesso (mesmo que o DLSS
// nao esteja disponivel - use Hphl_Dlss_Available para saber), 0 em falha.
HP_EXPORT int Hphl_Dlss_Init(void* instance, void* physicalDevice, void* device) {
  if (g_ngxInit) return 1;
  g_err[0] = 0;
  if (!instance || !physicalDevice || !device) {
    hpSetErr("Init: instance/physicalDevice/device nulos");
    return 0;
  }
  NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_Init(
      (unsigned long long)HP_DLSS_APPID, L"./",
      (VkInstance)instance, (VkPhysicalDevice)physicalDevice, (VkDevice)device);
  if (NVSDK_NGX_FAILED(r)) {
    hpSetErr("NVSDK_NGX_VULKAN_Init falhou: 0x%08x (%s)",
             (unsigned)r, hpNarrowW(GetNGXResultAsString(r)));
    return 0;
  }
  g_ngxInit = true;

  r = NVSDK_NGX_VULKAN_GetCapabilityParameters(&g_params);
  if (NVSDK_NGX_FAILED(r) || !g_params) {
    hpSetErr("GetCapabilityParameters falhou: 0x%08x (%s)",
             (unsigned)r, hpNarrowW(GetNGXResultAsString(r)));
    Hphl_Dlss_Shutdown();
    return 0;
  }

  int avail = 0;
  NVSDK_NGX_Result ra = g_params->Get(NVSDK_NGX_Parameter_SuperSampling_Available, &avail);
  if (NVSDK_NGX_FAILED(ra) || !avail) {
    int featRes = 0;
    NVSDK_NGX_Parameter_GetI(g_params, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &featRes);
    hpSetErr("DLSS indisponivel: SuperSampling_Available=%d FeatureInitResult=0x%08x (%s)",
             avail, (unsigned)featRes, hpNarrowW(GetNGXResultAsString((NVSDK_NGX_Result)featRes)));
    g_dlssAvail = false;
    return 1; // NGX ok, mas sem DLSS: Available() diz.
  }
  g_dlssAvail = true;
  return 1;
}

HP_EXPORT int Hphl_Dlss_Available() {
  return g_dlssAvail ? 1 : 0;
}

// Consulta o sizing otimo por preset. out aponta para 16 bytes (4 x u32:
// optimalW, optimalH, maxW, maxH) + 4 bytes de sharpness em out+16.
HP_EXPORT int Hphl_Dlss_QueryOptimal(int displayW, int displayH, int quality, void* out) {
  if (!g_ngxInit || !g_params) {
    hpSetErr("QueryOptimal: NGX nao inicializado");
    return 0;
  }
  unsigned int rw = 0, rh = 0, mw = 0, mh = 0, nw = 0, nh = 0;
  float sharp = 0.0f;
  NVSDK_NGX_Result r = NGX_DLSS_GET_OPTIMAL_SETTINGS(
      g_params, (unsigned)displayW, (unsigned)displayH,
      (NVSDK_NGX_PerfQuality_Value)quality,
      &rw, &rh, &mw, &mh, &nw, &nh, &sharp);
  if (NVSDK_NGX_FAILED(r)) {
    hpSetErr("GET_OPTIMAL_SETTINGS falhou: 0x%08x (%s)",
             (unsigned)r, hpNarrowW(GetNGXResultAsString(r)));
    return 0;
  }
  if (out) {
    uint32_t* o = (uint32_t*)out;
    o[0] = rw;
    o[1] = rh;
    o[2] = mw;
    o[3] = mh;
    memcpy((char*)out + 16, &sharp, 4);
  }
  return 1;
}

// Tamanho do scratch buffer (bytes) para o render W/H atual; 0 = nao usa,
// negativo = erro.
HP_EXPORT int Hphl_Dlss_ScratchSize(int renderW, int renderH) {
  if (!g_ngxInit || !g_params) return -1;
  NVSDK_NGX_Parameter_SetUI(g_params, NVSDK_NGX_Parameter_Width, (unsigned)renderW);
  NVSDK_NGX_Parameter_SetUI(g_params, NVSDK_NGX_Parameter_Height, (unsigned)renderH);
  size_t sz = 0;
  NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_GetScratchBufferSize(
      NVSDK_NGX_Feature_SuperSampling, g_params, &sz);
  if (NVSDK_NGX_FAILED(r)) {
    hpSetErr("GetScratchBufferSize falhou: 0x%08x (%s)",
             (unsigned)r, hpNarrowW(GetNGXResultAsString(r)));
    return -1;
  }
  return (int)sz;
}

// Registra o scratch buffer (VkBuffer do device). Deve ser chamado antes de
// CreateFeature/Eval se ScratchSize > 0.
HP_EXPORT int Hphl_Dlss_SetScratch(void* buffer, int sizeInBytes) {
  static NVSDK_NGX_Resource_VK scratchRes; // precisa viver enquanto o NGX usar
  if (!g_ngxInit || !g_params || !buffer) return 0;
  scratchRes = NVSDK_NGX_Create_Buffer_Resource_VK((VkBuffer)buffer, (unsigned)sizeInBytes, true);
  NVSDK_NGX_Parameter_SetVoidPointer(g_params, NVSDK_NGX_Parameter_Scratch, &scratchRes);
  g_params->Set(NVSDK_NGX_Parameter_Scratch_SizeInBytes, (unsigned long long)sizeInBytes);
  return 1;
}

// flags = bitmask NVSDK_NGX_DLSS_Feature_Flags (IsHDR=1, MVLowRes=2,
// MVJittered=4, DepthInverted=8, DoSharpening=32, AutoExposure=64).
HP_EXPORT int Hphl_Dlss_CreateFeature(
    void* cmd, int renderW, int renderH, int targetW, int targetH,
    int quality, int flags) {
  if (!g_ngxInit || !g_params || !g_dlssAvail) {
    hpSetErr("CreateFeature: NGX/DLSS indisponivel");
    return 0;
  }
  if (!cmd) {
    hpSetErr("CreateFeature: command buffer nulo");
    return 0;
  }
  if (g_feature) {
    NVSDK_NGX_VULKAN_ReleaseFeature(g_feature);
    g_feature = nullptr;
  }

  NVSDK_NGX_DLSS_Create_Params cp;
  memset(&cp, 0, sizeof(cp));
  cp.Feature.InWidth = (unsigned)renderW;
  cp.Feature.InHeight = (unsigned)renderH;
  cp.Feature.InTargetWidth = (unsigned)targetW;
  cp.Feature.InTargetHeight = (unsigned)targetH;
  cp.Feature.InPerfQualityValue = (NVSDK_NGX_PerfQuality_Value)quality;
  cp.InFeatureCreateFlags = flags;

  NVSDK_NGX_Result r = NGX_VULKAN_CREATE_DLSS_EXT((VkCommandBuffer)cmd, 1, 1, &g_feature, g_params, &cp);
  if (NVSDK_NGX_FAILED(r) || !g_feature) {
    hpSetErr("CreateFeature falhou: 0x%08x (%s)",
             (unsigned)r, hpNarrowW(GetNGXResultAsString(r)));
    g_feature = nullptr;
    return 0;
  }
  return 1;
}

// Avalia um frame. color/mv/out = RGBA16F/RG16F na resolucao de render
// (out na de target); depth = D32_SFLOAT. Todas as images precisam estar em
// VK_IMAGE_LAYOUT_GENERAL no momento do Eval.
HP_EXPORT int Hphl_Dlss_Eval(
    void* cmd,
    void* colorView, void* colorImage,
    void* depthView, void* depthImage,
    void* mvView, void* mvImage,
    void* outView, void* outImage,
    int colorFormat, int depthFormat, int mvFormat,
    int renderW, int renderH, int targetW, int targetH,
    double jitterX, double jitterY, double mvScaleX, double mvScaleY,
    int reset) {
  if (!g_ngxInit || !g_params || !g_feature) {
    hpSetErr("Eval: feature nao criada");
    return 0;
  }
  if (!cmd) {
    hpSetErr("Eval: command buffer nulo");
    return 0;
  }

  VkImageSubresourceRange rrC = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkImageSubresourceRange rrD = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};

  NVSDK_NGX_Resource_VK color = NVSDK_NGX_Create_ImageView_Resource_VK(
      (VkImageView)colorView, (VkImage)colorImage, rrC, (VkFormat)colorFormat,
      (unsigned)renderW, (unsigned)renderH, false);
  NVSDK_NGX_Resource_VK depth = NVSDK_NGX_Create_ImageView_Resource_VK(
      (VkImageView)depthView, (VkImage)depthImage, rrD, (VkFormat)depthFormat,
      (unsigned)renderW, (unsigned)renderH, false);
  NVSDK_NGX_Resource_VK mv = NVSDK_NGX_Create_ImageView_Resource_VK(
      (VkImageView)mvView, (VkImage)mvImage, rrC, (VkFormat)mvFormat,
      (unsigned)renderW, (unsigned)renderH, false);
  NVSDK_NGX_Resource_VK out = NVSDK_NGX_Create_ImageView_Resource_VK(
      (VkImageView)outView, (VkImage)outImage, rrC, (VkFormat)colorFormat,
      (unsigned)targetW, (unsigned)targetH, true);

  NVSDK_NGX_VK_DLSS_Eval_Params ep;
  memset(&ep, 0, sizeof(ep));
  ep.Feature.pInColor = &color;
  ep.Feature.pInOutput = &out;
  ep.Feature.InSharpness = 0.0f;
  ep.pInDepth = &depth;
  ep.pInMotionVectors = &mv;
  ep.InJitterOffsetX = (float)jitterX;
  ep.InJitterOffsetY = (float)jitterY;
  ep.InRenderSubrectDimensions = {(unsigned)renderW, (unsigned)renderH};
  ep.InReset = reset;
  ep.InMVScaleX = (float)mvScaleX;
  ep.InMVScaleY = (float)mvScaleY;

  NVSDK_NGX_Result r = NGX_VULKAN_EVALUATE_DLSS_EXT((VkCommandBuffer)cmd, g_feature, g_params, &ep);
  if (NVSDK_NGX_FAILED(r)) {
    hpSetErr("Eval falhou: 0x%08x (%s)",
             (unsigned)r, hpNarrowW(GetNGXResultAsString(r)));
    return 0;
  }
  return 1;
}

HP_EXPORT void Hphl_Dlss_ReleaseFeature() {
  if (g_ngxInit && g_feature) {
    NVSDK_NGX_VULKAN_ReleaseFeature(g_feature);
  }
  g_feature = nullptr;
}

HP_EXPORT void Hphl_Dlss_Shutdown() {
  if (!g_ngxInit) return;
  if (g_feature) {
    NVSDK_NGX_VULKAN_ReleaseFeature(g_feature);
    g_feature = nullptr;
  }
  if (g_params) {
    NVSDK_NGX_VULKAN_DestroyParameters(g_params);
    g_params = nullptr;
  }
  NVSDK_NGX_VULKAN_Shutdown1(nullptr);
  g_ngxInit = false;
  g_dlssAvail = false;
}

HP_EXPORT const char* Hphl_Dlss_LastError() {
  return g_err;
}
