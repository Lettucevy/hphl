/* ==========================================================================
 * vkdebug.c — Khronos validation layer, sem callback na linguagem.
 *
 * POR QUE EXISTE
 * A Khronos validation layer so' imprime diagnostics se a instancia criar um
 * VkDebugUtilsMessengerEXT com um callback. O HP-HL nao tem tipo de ponteiro-
 * de-função, entao nao da' para passar o callback da linguagem para a API.
 * Este modulo faz isso em C, dentro do runtime, onde o callback e' trivial:
 *
 *     hphl_vkdebug_enable()   -> localiza vulkan-1.dll, cria a instancia COM a
 *                               layer de validacao e registra um messenger que
 *                               escreve cada mensagem em stderr (prefixo [vkdbg]).
 *                               Idempotente. Retorna 1 se a layer carregou.
 *
 * O runtime nao linka -lvulkan-1 (quem linka e' o modulo do usuario que usa o
 * package vulkan), entao resolvemos os simbolos com LoadLibrary+GetProcAddress.
 * Assim o shim e' self-contained e nao adiciona dependencia de link a nada que
 * nao use Vulkan.
 *
 * O messenger e' filho da instancia (debug utils): precisa ser destruido
 * antes dela (VUID-vkDestroyInstance-instance-00629) — vk_debug_detach() faz
 * isso a partir da linguagem.
 * ========================================================================== */

#include "../runtime_api.h"

#if defined(_WIN32)
#include <windows.h>
#include <stdio.h>
#include <string.h>
#endif

/* ---- ponteiros de funcao vulcan (resolvidos em runtime) ---- */
typedef void* (*PFN_vkGetInstanceProcAddr)(void*, const char*);
typedef int (*PFN_vkCreateInstance)(const void*, const void*, void**);
typedef int (*PFN_vkCreateDebugUtilsMessengerEXT)(void*, const void*, const void*, void**);
typedef void (*PFN_vkDestroyDebugUtilsMessengerEXT)(void*, void*, const void*);

static PFN_vkCreateDebugUtilsMessengerEXT g_createMessenger = 0;
static PFN_vkGetInstanceProcAddr g_gipa = 0;
static void* g_loaderLib = 0;
static int g_enabled = 0;
static void* g_messenger = 0;

/* Callback da layer. Imprime em stderr, que e' onde o usuario/CLI ve. A
 * assinatura e' imposta pela API C; ignoramos tudo menos pCallbackData. */
#if defined(_WIN32)
static int __stdcall hphl_vkdebug_callback(
    int severity, int types, const void* pCallbackData, void* pUserData) {
  (void)severity; (void)types; (void)pUserData;
  /* VkDebugUtilsMessengerCallbackDataEXT: { sType(0) pNext(8) flags(16)
   * pMessageIdName(24) messageIdNumber(32) pMessage(40) } — pMessage e' a
   * string no offset 40 (8 e' o pNext). */
  if (pCallbackData) {
    const char* msg = *(const char**)((const char*)pCallbackData + 40);
    if (msg) {
      fprintf(stderr, "[vkdbg] %s\n", msg);
      fflush(stderr);
    }
  }
  /* VK_FALSE: nao' aborta no primeiro erro (continua e imprime tudo). */
  return 0;
}
#endif

/* Cria o messenger. Chamado depois que a instancia existe. */
int hphl_vkdebug_attach(void* instance) {
#if defined(_WIN32)
  if (g_enabled || !g_gipa) return g_enabled;
  /* vkCreateDebugUtilsMessengerEXT é uma extensão: só aparece via
   * vkGetInstanceProcAddr com a INSTÂNCIA (não com NULL). */
  g_createMessenger = (PFN_vkCreateDebugUtilsMessengerEXT)
      g_gipa(instance, "vkCreateDebugUtilsMessengerEXT");
  if (!g_createMessenger) {
    fprintf(stderr, "[vkdbg] messenger ausente: "
                    "vkCreateDebugUtilsMessengerEXT indisponivel via "
                    "GIPA(instance) (VK_EXT_debug_utils nao habilitada?)\n");
    return 0;
  }

  /* VkDebugUtilsMessengerCreateInfoEXT (48 bytes):
   * { sType(0,4) pNext(8) flags(16,4) messageSeverity(20,4) messageType(24,4)
   * pfnUserCallback(32) pUserData(40) }.
   * sType = 1000128004 (VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT)
   * severity = VERBOSE|INFO|WARNING|ERROR (0x1111)
   * type = GENERAL|VALIDATION|PERFORMANCE (0x7) — DEVICE_ADDRESS_BINDING
   * (0x8) exige VK_EXT_device_address_binding_report, por isso fica fora. */
  unsigned char ci[48];
  memset(ci, 0, sizeof(ci));
  *(int*)(ci + 0) = 1000128004;
  *(int*)(ci + 16) = 0;                          /* flags */
  *(int*)(ci + 20) = 0x1111;                     /* messageSeverity */
  *(int*)(ci + 24) = 0x7;                        /* messageType */
  *(void**)(ci + 32) = (void*)&hphl_vkdebug_callback; /* pfnUserCallback */
  *(void**)(ci + 40) = 0;                        /* pUserData */

  int res = g_createMessenger(instance, ci, 0, &g_messenger);
  if (res != 0 || !g_messenger) {
    fprintf(stderr, "[vkdbg] falha ao criar debug messenger (res=%d)\n", res);
    fflush(stderr);
    return 0;
  }
  g_enabled = 1;
  fprintf(stderr, "[vkdbg] messenger ativo — diagnostics em stderr\n");
  fflush(stderr);
  return 1;
#else
  (void)instance;
  return 0;
#endif
}

/* Destroi o messenger. Chame ANTES de vkDestroyInstance: o messenger e' filho
 * da instancia (VUID-vkDestroyInstance-instance-00629). Idempotente. */
void hphl_vkdebug_detach(void* instance) {
#if defined(_WIN32)
  if (!g_messenger || !g_gipa) return;
  PFN_vkDestroyDebugUtilsMessengerEXT destroy =
      (PFN_vkDestroyDebugUtilsMessengerEXT)
          g_gipa(instance, "vkDestroyDebugUtilsMessengerEXT");
  if (destroy) destroy(instance, g_messenger, 0);
  g_messenger = 0;
  g_enabled = 0;
#else
  (void)instance;
#endif
}

/* Prepara a layer. Chame ANTES de vkCreateInstance: localiza a DLL e seta
 * VK_LAYER_PATH. Resolve so o vkGetInstanceProcAddr aqui; o
 * vkCreateDebugUtilsMessengerEXT precisa da instância e é resolvido em
 * hphl_vkdebug_attach. Retorna 1 se a layer parece disponível. */
int hphl_vkdebug_enable(void) {
#if defined(_WIN32)
  if (g_enabled) return 1;
  if (!GetEnvironmentVariableA("HPHL_VK_VALIDATION", (char[8]){0}, 8)) return 0;

  /* A layer vive no SDK; sem VK_LAYER_PATH o loader não acha. */
  const char* sdk = getenv("VULKAN_SDK");
  if (sdk) {
    char lp[512];
    int n = _snprintf(lp, sizeof(lp), "%s\\Bin", sdk);
    if (n > 0) SetEnvironmentVariableA("VK_LAYER_PATH", lp);
  }

  g_loaderLib = (void*)LoadLibraryA("vulkan-1.dll");
  if (!g_loaderLib) {
    fprintf(stderr, "[vkdbg] não achei vulkan-1.dll\n");
    return 0;
  }
  g_gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress((HMODULE)g_loaderLib,
                                                     "vkGetInstanceProcAddr");
  if (!g_gipa) {
    fprintf(stderr, "[vkdbg] vkGetInstanceProcAddr ausente\n");
    return 0;
  }
  return 1;
#else
  return 0;
#endif
}
