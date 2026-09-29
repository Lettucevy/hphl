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
 * Como o messenger e' global e estatico, ele nao precisa ser destroyado; a
 * layer vive ate o processo sair, que e justo o que queremos no debug.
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
typedef void* (*PFN_vkCreateDebugUtilsMessengerEXT)(void*, const void*, const void*);
typedef void (*PFN_vkDestroyDebugUtilsMessengerEXT)(void*, void*, const void*);

static PFN_vkCreateDebugUtilsMessengerEXT g_createMessenger = 0;
static PFN_vkGetInstanceProcAddr g_gipa = 0;
static void* g_loaderLib = 0;
static int g_enabled = 0;

/* Callback da layer. Imprime em stderr, que e' onde o usuario/CLI ve. A
 * assinatura e' imposta pela API C; ignoramos tudo menos pCallbackData. */
#if defined(_WIN32)
static int __stdcall hphl_vkdebug_callback(
    int severity, int types, const void* pCallbackData, void* pUserData) {
  (void)severity; (void)types; (void)pUserData;
  /* VkDebugUtilsMessengerCallbackDataEXT: { sType, pMessageIdName, pMessageId,
   * pMessage, pNext, pUserData } — pMessage e' a string. */
  if (pCallbackData) {
    const char* msg = *(const char**)((const char*)pCallbackData + 8);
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
    /* Diagnóstico: lista o que a instância de fato oferece, para saber se a
     * extensão entrou e se a layer carregou. */
    fprintf(stderr, "[vkdbg] messenger ausente; VK_EXT_debug_utils=%d "
                    "layer carregada=%d\n",
            g_gipa(instance, "vkEnumerateInstanceExtensionProperties") ? 1 : 0,
            g_gipa(instance, "vkCreateDebugUtilsMessengerEXT") ? 1 : 0);
    /*.Instance Version via gipa(_NULL) mostra se é 1.0/1.1+ (debug_utils
     * só em 1.1+, e core em 1.3+ traz a função direto). */
    fprintf(stderr, "[vkdbg] gipa(NULL,CreateDebugUtils)=%p\n",
            (void*)g_gipa(0, "vkCreateDebugUtilsMessengerEXT"));
    return 0;
  }

  /* VkDebugUtilsMessengerCreateInfoEXT:
   * { sType, pNext, flags, pUserData, pfnUserCallback } = 40 bytes
   * sType = 1000128004 (VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT)
   * flags = todos os severities|tipos (0xFFFF) para nao' perder nada */
  unsigned char ci[40];
  memset(ci, 0, sizeof(ci));
  *(int*)(ci + 0) = 1000128004;
  *(int*)(ci + 8) = 0xFFFF;                       /* flags */
  *(void**)(ci + 16) = 0;                        /* pUserData */
  *(void**)(ci + 24) = (void*)&hphl_vkdebug_callback; /* pfnUserCallback */

  void* messenger = g_createMessenger(instance, ci, 0);
  if (!messenger) {
    fprintf(stderr, "[vkdbg] falha ao criar debug messenger\n");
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
