#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <timeapi.h>
#include <d3d11.h>
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shlobj.h>
#include <psapi.h>
#include <shobjidl.h>

#include "cimgui/imgui/imgui.h"
#include "cimgui/imgui/imgui_internal.h"
#include "cimgui/imgui/backends/imgui_impl_win32.h"
#include "cimgui/imgui/backends/imgui_impl_dx11.h"
#include "cimgui/imgui/backends/imgui_impl_vulkan.h"

enum HphlBackend {
    BACKEND_NONE = 0,
    BACKEND_DX11 = 1,
    BACKEND_VULKAN = 2
};

static HphlBackend              g_Backend = BACKEND_NONE;
static HWND                     g_hWnd = NULL;
static WNDPROC                  g_pOriginalWndProc = NULL;
static bool                     g_bShouldClose = false;

// ---- DirectX 11 Globals ----
static ID3D11Device*            g_pd3dDevice = NULL;
static ID3D11DeviceContext*     g_pd3dDeviceContext = NULL;
static IDXGISwapChain*          g_pSwapChain = NULL;
static ID3D11RenderTargetView*  g_mainRenderTargetView = NULL;

// ---- Vulkan Globals ----
static VkAllocationCallbacks*   g_VkAllocator = NULL;
static VkInstance               g_VkInstance = VK_NULL_HANDLE;
static VkPhysicalDevice         g_VkPhysicalDevice = VK_NULL_HANDLE;
static VkDevice                 g_VkDevice = VK_NULL_HANDLE;
static uint32_t                 g_VkQueueFamily = (uint32_t)-1;
static VkQueue                  g_VkQueue = VK_NULL_HANDLE;
static VkPipelineCache          g_VkPipelineCache = VK_NULL_HANDLE;
static VkDescriptorPool         g_VkDescriptorPool = VK_NULL_HANDLE;
static ImGui_ImplVulkanH_Window g_VkMainWindowData;
static uint32_t                 g_VkMinImageCount = 3;
static bool                     g_VkSwapChainRebuild = false;
static int                      g_CurrentVSync = 0;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

extern "C" __declspec(dllexport) void Hphl_ImGui_Resize(int width, int height);

static LRESULT CALLBACK SubclassWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg) {
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            int w = (int)LOWORD(lParam);
            int h = (int)HIWORD(lParam);
            Hphl_ImGui_Resize(w, h);
        }
        break;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU)
            return 0;
        break;
    case WM_CLOSE:
        g_bShouldClose = true;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return CallWindowProc(g_pOriginalWndProc, hWnd, msg, wParam, lParam);
}

extern "C" __declspec(dllexport) void Hphl_ImGui_SetTheme(int themeId);

static void SetupFontsAndStyle() {
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    ImFontConfig font_cfg;
    font_cfg.OversampleH = 2;
    font_cfg.OversampleV = 2;
    if (GetFileAttributesA("C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.0f, &font_cfg);
    } else if (GetFileAttributesA("C:\\Windows\\Fonts\\consola.ttf") != INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 16.0f, &font_cfg);
    } else {
        io.Fonts->AddFontDefault();
    }

    // Carregar e mesclar fonte RemixIcon (Unicode PUA: 0xEA00 - 0xF8FF)
    static const ImWchar icons_ranges[] = { 0xEA00, 0xF8FF, 0 };
    ImFontConfig icons_config;
    icons_config.MergeMode = true;
    icons_config.PixelSnapH = true;
    icons_config.OversampleH = 2;
    icons_config.OversampleV = 2;
    icons_config.GlyphMinAdvanceX = 16.0f;

    const char* remix_paths[] = {
        "remixicon.ttf",
        "ide/remixicon.ttf",
        "packages/imgui/remixicon.ttf",
        "C:\\Projetos\\HPHL\\ide\\remixicon.ttf",
        "C:\\Projetos\\HPHL\\packages\\imgui\\remixicon.ttf"
    };
    for (int i = 0; i < 5; i++) {
        if (GetFileAttributesA(remix_paths[i]) != INVALID_FILE_ATTRIBUTES) {
            io.Fonts->AddFontFromFileTTF(remix_paths[i], 16.0f, &icons_config, icons_ranges);
            break;
        }
    }

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 5.0f;
    style.ChildRounding = 5.0f;
    style.FrameRounding = 5.0f;
    style.PopupRounding = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 5.0f;
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.FramePadding = ImVec2(8.0f, 5.0f);
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;

    // Color Wheel + Alpha Bar como padrão global para todo ColorEdit / ColorPicker!
    ImGui::SetColorEditOptions(
        ImGuiColorEditFlags_PickerHueWheel |
        ImGuiColorEditFlags_AlphaBar |
        ImGuiColorEditFlags_AlphaPreviewHalf |
        ImGuiColorEditFlags_DisplayRGB |
        ImGuiColorEditFlags_DisplayHex
    );

    Hphl_ImGui_SetTheme(0);
}

// ==== Vulkan Internal Routines ====
// Minimized (or zero-area) windows must never block the frame loop:
// with UINT64_MAX waits, acquire/fence can stall forever while the window
// is iconic, freezing message pumping ("Not Responding"). Bounded waits +
// early-outs keep the loop alive; HPHL side additionally skips UI work.
static bool Hphl_IsWindowMinimized() {
    if (!g_hWnd) return false;
    if (IsIconic(g_hWnd)) return true;
    RECT rect;
    if (!GetClientRect(g_hWnd, &rect)) return true;
    return (rect.right - rect.left) <= 0 || (rect.bottom - rect.top) <= 0;
}

static void LogVk(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    FILE* f = fopen("C:\\Projetos\\ProkionEngine\\build\\bin\\vk_debug.log", "a");
    if (f) {
        vfprintf(f, fmt, args);
        fflush(f);
        fclose(f);
    }
    va_end(args);
}

static int s_DbgFrameCount = 0;

static void VkFrameRender(ImGui_ImplVulkanH_Window* wd, ImDrawData* draw_data) {
    if (s_DbgFrameCount < 5) {
        printf("[VkDbg] VkFrameRender: wd=%p swapchain=%p frames=%d w=%d h=%d iconic=%d\n",
            wd, wd ? wd->Swapchain : 0, wd ? wd->Frames.Size : 0, wd ? wd->Width : 0, wd ? wd->Height : 0, IsIconic(g_hWnd));
        fflush(stdout);
    }
    if (!wd || wd->Swapchain == VK_NULL_HANDLE || wd->Frames.Size == 0) {
        if (s_DbgFrameCount < 5) { LogVk("[VkDbg] VkFrameRender early-out: wd null or swapchain null or frames 0\n"); }
        return;
    }
    if (wd->Width == 0 || wd->Height == 0) {
        if (s_DbgFrameCount < 5) { LogVk("[VkDbg] VkFrameRender early-out: wd->Width=%d, Height=%d\n", wd->Width, wd->Height); }
        return;
    }
    if (Hphl_IsWindowMinimized()) {
        if (s_DbgFrameCount < 5) { LogVk("[VkDbg] VkFrameRender early-out: window minimized\n"); }
        return;
    }
    VkSemaphore image_acquired_semaphore  = wd->FrameSemaphores[wd->SemaphoreIndex].ImageAcquiredSemaphore;
    VkSemaphore render_complete_semaphore = wd->FrameSemaphores[wd->SemaphoreIndex].RenderCompleteSemaphore;
    VkResult err = vkAcquireNextImageKHR(g_VkDevice, wd->Swapchain, 100000000, image_acquired_semaphore, VK_NULL_HANDLE, &wd->FrameIndex);
    if (s_DbgFrameCount < 5) { LogVk("[VkDbg] vkAcquireNextImageKHR returned %d, FrameIndex=%u, SemIdx=%u\n", err, wd->FrameIndex, wd->SemaphoreIndex); }
    if (err == VK_ERROR_OUT_OF_DATE_KHR) {
        g_VkSwapChainRebuild = true;
        return;
    }
    if (err == VK_SUBOPTIMAL_KHR) {
        g_VkSwapChainRebuild = true;
    } else if (err != VK_SUCCESS) {
        return;
    }

    ImGui_ImplVulkanH_Frame* fd = &wd->Frames[wd->FrameIndex];
    err = vkWaitForFences(g_VkDevice, 1, &fd->Fence, VK_TRUE, 100000000);
    if (s_DbgFrameCount < 5) { LogVk("[VkDbg] vkWaitForFences returned %d\n", err); }
    if (err != VK_SUCCESS)
        return;
    vkResetFences(g_VkDevice, 1, &fd->Fence);

    vkResetCommandPool(g_VkDevice, fd->CommandPool, 0);
    VkCommandBufferBeginInfo info = {};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    info.flags |= VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(fd->CommandBuffer, &info);

    VkRenderPassBeginInfo rp_info = {};
    rp_info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rp_info.renderPass = wd->RenderPass;
    rp_info.framebuffer = fd->Framebuffer;
    rp_info.renderArea.extent.width = wd->Width;
    rp_info.renderArea.extent.height = wd->Height;
    rp_info.clearValueCount = 1;
    rp_info.pClearValues = &wd->ClearValue;
    if (s_DbgFrameCount < 5) {
        LogVk("[VkDbg] FrameRender: extent=%dx%d clear=[%.2f,%.2f,%.2f,%.2f] cmdLists=%d totalVtx=%d dispSize=[%.1f,%.1f]\n",
            wd->Width, wd->Height,
            wd->ClearValue.color.float32[0], wd->ClearValue.color.float32[1], wd->ClearValue.color.float32[2], wd->ClearValue.color.float32[3],
            draw_data ? draw_data->CmdListsCount : -1,
            draw_data ? draw_data->TotalVtxCount : -1,
            draw_data ? draw_data->DisplaySize.x : 0.0f,
            draw_data ? draw_data->DisplaySize.y : 0.0f);
    }
    vkCmdBeginRenderPass(fd->CommandBuffer, &rp_info, VK_SUBPASS_CONTENTS_INLINE);

    ImGui_ImplVulkan_RenderDrawData(draw_data, fd->CommandBuffer);

    vkCmdEndRenderPass(fd->CommandBuffer);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit_info = {};
    submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.waitSemaphoreCount = 1;
    submit_info.pWaitSemaphores = &image_acquired_semaphore;
    submit_info.pWaitDstStageMask = &wait_stage;
    submit_info.commandBufferCount = 1;
    submit_info.pCommandBuffers = &fd->CommandBuffer;
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores = &render_complete_semaphore;

    vkEndCommandBuffer(fd->CommandBuffer);
    err = vkQueueSubmit(g_VkQueue, 1, &submit_info, fd->Fence);
    if (s_DbgFrameCount < 5) { LogVk("[VkDbg] vkQueueSubmit returned %d\n", err); }
}

static void VkFramePresent(ImGui_ImplVulkanH_Window* wd) {
    if (g_VkSwapChainRebuild) {
        if (s_DbgFrameCount < 5) { LogVk("[VkDbg] VkFramePresent early-out: g_VkSwapChainRebuild is true\n"); }
        return;
    }
    if (!wd || wd->Swapchain == VK_NULL_HANDLE)
        return;
    if (Hphl_IsWindowMinimized())
        return;
    VkSemaphore render_complete_semaphore = wd->FrameSemaphores[wd->SemaphoreIndex].RenderCompleteSemaphore;
    VkPresentInfoKHR info = {};
    info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &render_complete_semaphore;
    info.swapchainCount = 1;
    info.pSwapchains = &wd->Swapchain;
    info.pImageIndices = &wd->FrameIndex;
    VkResult err = vkQueuePresentKHR(g_VkQueue, &info);
    if (s_DbgFrameCount < 5) { LogVk("[VkDbg] vkQueuePresentKHR returned %d\n", err); }
    if (err == VK_ERROR_OUT_OF_DATE_KHR || err == VK_SUBOPTIMAL_KHR)
        g_VkSwapChainRebuild = true;
    wd->SemaphoreIndex = (wd->SemaphoreIndex + 1) % wd->SemaphoreCount;
    s_DbgFrameCount++;
}

#ifdef __cplusplus
extern "C" {
#endif

__declspec(dllexport) const char* Hphl_ImGui_GetBackendName() {
    if (g_Backend == BACKEND_VULKAN) return "Vulkan 1.3 (Nativo Multiplataforma)";
    if (g_Backend == BACKEND_DX11) return "DirectX 11 (Nativo Windows)";
    return "Nenhum";
}

__declspec(dllexport) int Hphl_ImGui_GetBackendType() {
    return (int)g_Backend;
}

__declspec(dllexport) int Hphl_ImGui_WndProcHandler(void* hwnd, unsigned int msg, unsigned __int64 wp, __int64 lp) {
    return (int)ImGui_ImplWin32_WndProcHandler((HWND)hwnd, (UINT)msg, (WPARAM)wp, (LPARAM)lp);
}

__declspec(dllexport) bool Hphl_ImGui_ShouldClose() {
    return g_bShouldClose;
}

__declspec(dllexport) bool Hphl_ImGui_IsMinimized() {
    bool min = Hphl_IsWindowMinimized();
    static int minCount = 0;
    if (minCount < 5 || (min && minCount < 20)) {
        RECT r = {0};
        GetClientRect(g_hWnd, &r);
        printf("[VkDbg] Hphl_ImGui_IsMinimized=%d (iconic=%d, rect=[%ld,%ld,%ld,%ld])\n",
            min ? 1 : 0, IsIconic(g_hWnd) ? 1 : 0, r.left, r.top, r.right, r.bottom);
        fflush(stdout);
        minCount++;
    }
    return min;
}

__declspec(dllexport) void Hphl_ImGui_SetShouldClose(bool close) {
    g_bShouldClose = close;
}

__declspec(dllexport) void* Hphl_ImGui_GetVkInstance() {
    return (void*)g_VkInstance;
}

__declspec(dllexport) void* Hphl_ImGui_GetVkPhysicalDevice() {
    return (void*)g_VkPhysicalDevice;
}

__declspec(dllexport) void* Hphl_ImGui_GetVkDevice() {
    return (void*)g_VkDevice;
}

__declspec(dllexport) void* Hphl_ImGui_GetVkQueue() {
    return (void*)g_VkQueue;
}

__declspec(dllexport) int Hphl_ImGui_GetVkQueueFamily() {
    return (int)g_VkQueueFamily;
}

__declspec(dllexport) void* Hphl_ImGui_CreateTextureDescriptor(void* sampler, void* image_view, int image_layout) {
    if (g_Backend == BACKEND_VULKAN) {
        if (!image_view) return NULL;
        return (void*)ImGui_ImplVulkan_AddTexture((VkSampler)sampler, (VkImageView)image_view, (VkImageLayout)image_layout);
    } else if (g_Backend == BACKEND_DX11) {
        return image_view;
    }
    return NULL;
}

__declspec(dllexport) void Hphl_ImGui_DestroyTextureDescriptor(void* descriptor_set) {
    if (g_Backend == BACKEND_VULKAN) {
        if (descriptor_set) {
            if (g_VkDevice != VK_NULL_HANDLE) {
                vkDeviceWaitIdle(g_VkDevice);
            }
            ImGui_ImplVulkan_RemoveTexture((VkDescriptorSet)descriptor_set);
        }
    }
}

static int ImGui_ImplWin32_CreateVkSurface(ImGuiViewport* viewport, ImU64 vk_instance, const void* vk_allocator, ImU64* out_vk_surface) {
    VkWin32SurfaceCreateInfoKHR createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    createInfo.hwnd = (HWND)viewport->PlatformHandleRaw;
    createInfo.hinstance = ::GetModuleHandle(nullptr);
    return (int)vkCreateWin32SurfaceKHR((VkInstance)vk_instance, &createInfo, (VkAllocationCallbacks*)vk_allocator, (VkSurfaceKHR*)out_vk_surface);
}

static bool Hphl_HasDeviceExtension(VkPhysicalDevice phys, const char* name) {
    uint32_t count = 0;
    if (vkEnumerateDeviceExtensionProperties(phys, nullptr, &count, nullptr) != VK_SUCCESS || count == 0)
        return false;
    VkExtensionProperties* props = (VkExtensionProperties*)malloc(sizeof(VkExtensionProperties) * count);
    if (!props) return false;
    bool found = false;
    if (vkEnumerateDeviceExtensionProperties(phys, nullptr, &count, props) == VK_SUCCESS) {
        for (uint32_t i = 0; i < count; i++) {
            if (strcmp(props[i].extensionName, name) == 0) { found = true; break; }
        }
    }
    free(props);
    return found;
}

static VkDebugUtilsMessengerEXT g_VkDebugMessenger = VK_NULL_HANDLE;

static VKAPI_ATTR VkBool32 VKAPI_CALL Hphl_VkDebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
    void* pUserData)
{
    (void)severity; (void)type; (void)pUserData;
    if (pCallbackData && pCallbackData->pMessage) {
        fprintf(stderr, "[vkdbg] %s\n", pCallbackData->pMessage);
        fflush(stderr);
        LogVk("[vkdbg] %s\n", pCallbackData->pMessage);
    }
    return VK_FALSE;
}

__declspec(dllexport) bool Hphl_ImGui_InitVulkan(void* hwnd) {
    g_hWnd = (HWND)hwnd;
    if (!g_hWnd) return false;
    g_bShouldClose = false;
    timeBeginPeriod(1);
    LogVk("[VkDbg] Hphl_ImGui_InitVulkan called hwnd=%p\n", hwnd);

    // 1. Instance. O renderer do viewport usa BDA, descriptor indexing e
    // ray query; a API 1.3 deixa BDA/sync2/dynamic rendering no core. O
    // device do ImGui e o MESMO do viewport, entao ele precisa das features
    // (shaderInt64 incluso: o clusterlight.comp usa buffer_reference/Int64).
    uint32_t loaderVer = VK_API_VERSION_1_2;
    vkEnumerateInstanceVersion(&loaderVer);
    uint32_t apiVer = loaderVer >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : loaderVer;
    VkApplicationInfo appInfo = {};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "HP-HL Vulkan ImGui";
    appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    appInfo.pEngineName = "HP-HL";
    appInfo.engineVersion = VK_MAKE_VERSION(1, 0, 0);
    appInfo.apiVersion = apiVer;

    const char* instance_extensions[4];
    uint32_t inst_ext_count = 0;
    instance_extensions[inst_ext_count++] = "VK_KHR_surface";
    instance_extensions[inst_ext_count++] = "VK_KHR_win32_surface";

    const char* instance_layers[2] = { "VK_LAYER_KHRONOS_validation" };
    uint32_t inst_layer_count = 0;

    char valBuf[8] = {0};
    bool wantValidation = (GetEnvironmentVariableA("HPHL_VK_VALIDATION", valBuf, sizeof(valBuf)) > 0 && valBuf[0] == '1');
    if (wantValidation) {
        char lpBuf[512] = {0};
        if (GetEnvironmentVariableA("VK_LAYER_PATH", lpBuf, sizeof(lpBuf)) == 0) {
            const char* sdk = getenv("VULKAN_SDK");
            if (sdk) {
                char p[512];
                snprintf(p, sizeof(p), "%s\\Bin", sdk);
                SetEnvironmentVariableA("VK_LAYER_PATH", p);
            } else if (GetFileAttributesA("C:\\VulkanSDK\\1.4.313.1\\Bin\\VkLayer_khronos_validation.json") != INVALID_FILE_ATTRIBUTES) {
                SetEnvironmentVariableA("VK_LAYER_PATH", "C:\\VulkanSDK\\1.4.313.1\\Bin");
            }
        }
        LogVk("[VkDbg] Validation layer requested. VK_LAYER_PATH configured.\n");
        uint32_t layerCount = 0;
        vkEnumerateInstanceLayerProperties(&layerCount, NULL);
        if (layerCount > 0) {
            VkLayerProperties* availLayers = (VkLayerProperties*)malloc(sizeof(VkLayerProperties) * layerCount);
            if (availLayers) {
                vkEnumerateInstanceLayerProperties(&layerCount, availLayers);
                for (uint32_t li = 0; li < layerCount; li++) {
                    if (strcmp(availLayers[li].layerName, "VK_LAYER_KHRONOS_validation") == 0) {
                        instance_extensions[inst_ext_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
                        inst_layer_count = 1;
                        LogVk("[VkDbg] Found and enabled VK_LAYER_KHRONOS_validation\n");
                        break;
                    }
                }
                free(availLayers);
            }
        }
        if (inst_layer_count == 0) {
            LogVk("[VkDbg] Aviso: HPHL_VK_VALIDATION=1 ativa, mas VK_LAYER_KHRONOS_validation nao encontrada nos layers disponiveis.\n");
            printf("[HP-HL Vulkan] Aviso: HPHL_VK_VALIDATION=1 ativa, mas VK_LAYER_KHRONOS_validation nao esta instalada no sistema. Continuando em Vulkan nativo sem layer...\n");
        }
    }

    VkInstanceCreateInfo create_info = {};
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.pApplicationInfo = &appInfo;
    create_info.enabledExtensionCount = inst_ext_count;
    create_info.ppEnabledExtensionNames = instance_extensions;
    create_info.enabledLayerCount = inst_layer_count;
    create_info.ppEnabledLayerNames = instance_layers;

    VkResult err = vkCreateInstance(&create_info, g_VkAllocator, &g_VkInstance);
    if (err != VK_SUCCESS) {
        printf("[HP-HL Vulkan] Falha ao criar VkInstance (código %d)\n", err);
        return false;
    }

    if (wantValidation) {
        auto pfnCreateDbg = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_VkInstance, "vkCreateDebugUtilsMessengerEXT");
        if (pfnCreateDbg) {
            VkDebugUtilsMessengerCreateInfoEXT dbgCI = {};
            dbgCI.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            dbgCI.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            dbgCI.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            dbgCI.pfnUserCallback = Hphl_VkDebugCallback;
            if (pfnCreateDbg(g_VkInstance, &dbgCI, g_VkAllocator, &g_VkDebugMessenger) == VK_SUCCESS) {
                fprintf(stderr, "[vkdbg] ImGui Vulkan debug messenger ativo — validation layers conectadas ao Editor\n");
                fflush(stderr);
            }
        }
    }

    // 2. Win32 Surface
    VkWin32SurfaceCreateInfoKHR sci = {};
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hwnd = g_hWnd;
    sci.hinstance = GetModuleHandle(NULL);
    err = vkCreateWin32SurfaceKHR(g_VkInstance, &sci, g_VkAllocator, &g_VkMainWindowData.Surface);
    if (err != VK_SUCCESS) {
        printf("[HP-HL Vulkan] Falha ao criar Win32 Surface (código %d)\n", err);
        return false;
    }

    // 3. Physical Device & Queue Family
    g_VkPhysicalDevice = ImGui_ImplVulkanH_SelectPhysicalDevice(g_VkInstance);
    if (g_VkPhysicalDevice == VK_NULL_HANDLE) {
        printf("[HP-HL Vulkan] Nenhuma GPU compatível com Vulkan encontrada.\n");
        return false;
    }

    g_VkQueueFamily = ImGui_ImplVulkanH_SelectQueueFamilyIndex(g_VkPhysicalDevice);
    if (g_VkQueueFamily == (uint32_t)-1) {
        printf("[HP-HL Vulkan] Nenhuma Graphics Queue compatível encontrada.\n");
        return false;
    }

    VkBool32 wsiSupport = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(g_VkPhysicalDevice, g_VkQueueFamily, g_VkMainWindowData.Surface, &wsiSupport);
    if (wsiSupport != VK_TRUE) {
        printf("[HP-HL Vulkan] Sem suporte a WSI na GPU selecionada.\n");
        return false;
    }

    // 4. Logical Device
    //
    // O viewport do editor roda no MESMO device deste backend. Por isso o
    // device precisa das features que o HybridRenderer usa: BDA (e o
    // shaderInt64 que o buffer_reference/PhysicalStorageBuffer64 declara),
    // descriptor indexing/UAB, scalar layout, sync2, dynamic rendering,
    // drawIndirectCount e ray query + acceleration structure. Antes, o device
    // era criado "seco" (so swapchain) e o HybridVK, ao empresta-lo, desligava
    // ray query/AS — o viewport nao era 1:1 com o Player.
    VkPhysicalDeviceProperties phys_props = {};
    vkGetPhysicalDeviceProperties(g_VkPhysicalDevice, &phys_props);
    bool api13 = phys_props.apiVersion >= VK_API_VERSION_1_3;

    bool hasAS = Hphl_HasDeviceExtension(g_VkPhysicalDevice, VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME);
    bool hasRQ = hasAS && Hphl_HasDeviceExtension(g_VkPhysicalDevice, VK_KHR_RAY_QUERY_EXTENSION_NAME);
    bool hasDef = hasAS && Hphl_HasDeviceExtension(g_VkPhysicalDevice, VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
    bool hasBudget = Hphl_HasDeviceExtension(g_VkPhysicalDevice, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    bool hasNgx = Hphl_HasDeviceExtension(g_VkPhysicalDevice, "VK_NVX_binary_import");
    bool hasNgxView = hasNgx && Hphl_HasDeviceExtension(g_VkPhysicalDevice, "VK_NVX_image_view_handle");

    const char* device_extensions[8];
    uint32_t dev_ext_count = 0;
    device_extensions[dev_ext_count++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (hasAS) device_extensions[dev_ext_count++] = VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
    if (hasDef) device_extensions[dev_ext_count++] = VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
    if (hasRQ) device_extensions[dev_ext_count++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
    if (hasBudget) device_extensions[dev_ext_count++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    if (hasNgx) device_extensions[dev_ext_count++] = "VK_NVX_binary_import";
    if (hasNgxView) device_extensions[dev_ext_count++] = "VK_NVX_image_view_handle";

    // Pergunta ao driver o que ele suporta e liga so' o que existe. As
    // features que o motor consulta (HybridVK) tem que estar habilitadas no
    // DEVICE, nao so' no physical device.
    VkPhysicalDeviceVulkan12Features sup12 = {};
    sup12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    VkPhysicalDeviceVulkan13Features sup13 = {};
    sup13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR supAS = {};
    supAS.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    VkPhysicalDeviceRayQueryFeaturesKHR supRQ = {};
    supRQ.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    VkPhysicalDeviceFeatures2 sup = {};
    sup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    sup.pNext = &sup12;
    if (api13) sup12.pNext = &sup13;
    if (hasAS) {
        if (api13) sup13.pNext = &supAS; else sup12.pNext = &supAS;
        if (hasRQ) supAS.pNext = &supRQ;
    }
    vkGetPhysicalDeviceFeatures2(g_VkPhysicalDevice, &sup);

    VkPhysicalDeviceFeatures fCore = {};
    fCore.samplerAnisotropy = sup.features.samplerAnisotropy;
    fCore.shaderInt64 = sup.features.shaderInt64;
    fCore.drawIndirectFirstInstance = sup.features.drawIndirectFirstInstance;

    VkPhysicalDeviceVulkan12Features f12 = {};
    f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    f12.drawIndirectCount = sup12.drawIndirectCount;
    f12.shaderFloat16 = sup12.shaderFloat16;
    f12.descriptorIndexing = sup12.descriptorIndexing;
    f12.runtimeDescriptorArray = sup12.runtimeDescriptorArray;
    f12.scalarBlockLayout = sup12.scalarBlockLayout;
    f12.bufferDeviceAddress = sup12.bufferDeviceAddress;
    f12.descriptorBindingSampledImageUpdateAfterBind = sup12.descriptorBindingSampledImageUpdateAfterBind;
    f12.descriptorBindingStorageImageUpdateAfterBind = sup12.descriptorBindingStorageImageUpdateAfterBind;
    f12.descriptorBindingStorageBufferUpdateAfterBind = sup12.descriptorBindingStorageBufferUpdateAfterBind;
    f12.descriptorBindingUpdateUnusedWhilePending = sup12.descriptorBindingUpdateUnusedWhilePending;
    f12.descriptorBindingPartiallyBound = sup12.descriptorBindingPartiallyBound;
    f12.descriptorBindingVariableDescriptorCount = sup12.descriptorBindingVariableDescriptorCount;
    f12.shaderSampledImageArrayNonUniformIndexing = sup12.shaderSampledImageArrayNonUniformIndexing;
    f12.shaderStorageImageArrayNonUniformIndexing = sup12.shaderStorageImageArrayNonUniformIndexing;
    f12.shaderStorageBufferArrayNonUniformIndexing = sup12.shaderStorageBufferArrayNonUniformIndexing;
    f12.samplerFilterMinmax = sup12.samplerFilterMinmax;

    VkPhysicalDeviceVulkan13Features f13 = {};
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.synchronization2 = sup13.synchronization2;
    f13.dynamicRendering = sup13.dynamicRendering;
    f13.shaderDemoteToHelperInvocation = sup13.shaderDemoteToHelperInvocation;

    VkPhysicalDeviceAccelerationStructureFeaturesKHR fAS = {};
    fAS.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    fAS.accelerationStructure = (hasAS && supAS.accelerationStructure) ? VK_TRUE : VK_FALSE;

    VkPhysicalDeviceRayQueryFeaturesKHR fRQ = {};
    fRQ.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    fRQ.rayQuery = (hasRQ && supRQ.rayQuery) ? VK_TRUE : VK_FALSE;

    VkPhysicalDeviceFeatures2 feats = {};
    feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    feats.features = fCore;
    feats.pNext = &f12;
    if (api13) f12.pNext = &f13;
    if (hasAS) {
        if (api13) f13.pNext = &fAS; else f12.pNext = &fAS;
        if (hasRQ) fAS.pNext = &fRQ;
    }

    float queue_priority[] = { 1.0f };
    VkDeviceQueueCreateInfo queue_info = {};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueFamilyIndex = g_VkQueueFamily;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = queue_priority;

    VkDeviceCreateInfo dev_info = {};
    dev_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dev_info.queueCreateInfoCount = 1;
    dev_info.pQueueCreateInfos = &queue_info;
    dev_info.enabledExtensionCount = dev_ext_count;
    dev_info.ppEnabledExtensionNames = device_extensions;
    dev_info.pNext = &feats;

    err = vkCreateDevice(g_VkPhysicalDevice, &dev_info, g_VkAllocator, &g_VkDevice);
    if (err != VK_SUCCESS) {
        printf("[HP-HL Vulkan] Falha ao criar Logical Device (código %d)\n", err);
        return false;
    }
    vkGetDeviceQueue(g_VkDevice, g_VkQueueFamily, 0, &g_VkQueue);

    // 5. Descriptor Pool
    VkDescriptorPoolSize pool_sizes[] = {
        { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 64 },
        { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 64 },
        { VK_DESCRIPTOR_TYPE_SAMPLER, 64 },
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 64 }
    };
    VkDescriptorPoolCreateInfo pool_info = {};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool_info.maxSets = 256;
    pool_info.poolSizeCount = (uint32_t)(sizeof(pool_sizes) / sizeof(pool_sizes[0]));
    pool_info.pPoolSizes = pool_sizes;
    err = vkCreateDescriptorPool(g_VkDevice, &pool_info, g_VkAllocator, &g_VkDescriptorPool);
    if (err != VK_SUCCESS) {
        printf("[HP-HL Vulkan] Falha ao criar Descriptor Pool (código %d)\n", err);
        return false;
    }

    // 6. Swapchain Window
    RECT rect;
    GetClientRect(g_hWnd, &rect);
    int width = rect.right - rect.left;
    int height = rect.bottom - rect.top;
    if (width <= 0) width = 1280;
    if (height <= 0) height = 800;

    const VkFormat requestFormats[] = { VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
    g_VkMainWindowData.SurfaceFormat = ImGui_ImplVulkanH_SelectSurfaceFormat(g_VkPhysicalDevice, g_VkMainWindowData.Surface, requestFormats, 2, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
    
    // V-Sync OFF por padrão (máxima responsividade sem lock de taxa): prioriza IMMEDIATE ou MAILBOX
    VkPresentModeKHR present_modes[] = { VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_FIFO_KHR };
    g_VkMainWindowData.PresentMode = ImGui_ImplVulkanH_SelectPresentMode(g_VkPhysicalDevice, g_VkMainWindowData.Surface, present_modes, 3);
    printf("[HP-HL Vulkan] Swapchain PresentMode selecionado: %d (0=IMMEDIATE, 1=MAILBOX, 2=FIFO)\n", (int)g_VkMainWindowData.PresentMode);

    g_VkMainWindowData.AttachmentDesc.format = VK_FORMAT_UNDEFINED;
    g_VkMainWindowData.AttachmentDesc.samples = VK_SAMPLE_COUNT_1_BIT;
    g_VkMainWindowData.AttachmentDesc.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    g_VkMainWindowData.AttachmentDesc.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    g_VkMainWindowData.AttachmentDesc.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    g_VkMainWindowData.AttachmentDesc.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    g_VkMainWindowData.AttachmentDesc.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    g_VkMainWindowData.AttachmentDesc.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    ImGui_ImplVulkanH_CreateOrResizeWindow(g_VkInstance, g_VkPhysicalDevice, g_VkDevice, &g_VkMainWindowData, g_VkQueueFamily, g_VkAllocator, width, height, g_VkMinImageCount, 0);
    LogVk("[VkDbg] MainWindowData initialized: format=%d presentMode=%d renderPass=%p swapchain=%p extent=%dx%d\n",
        (int)g_VkMainWindowData.SurfaceFormat.format, (int)g_VkMainWindowData.PresentMode,
        (void*)g_VkMainWindowData.RenderPass, (void*)g_VkMainWindowData.Swapchain,
        g_VkMainWindowData.Width, g_VkMainWindowData.Height);

    // 7. Context & Style
    ImGui::CreateContext();
    SetupFontsAndStyle();

    // 8. Backends
    ImGui_ImplWin32_Init(g_hWnd);
    ImGui::GetPlatformIO().Platform_CreateVkSurface = ImGui_ImplWin32_CreateVkSurface;
    ImGui_ImplVulkan_InitInfo init_info = {};
    init_info.Instance = g_VkInstance;
    init_info.PhysicalDevice = g_VkPhysicalDevice;
    init_info.Device = g_VkDevice;
    init_info.QueueFamily = g_VkQueueFamily;
    init_info.Queue = g_VkQueue;
    init_info.PipelineCache = g_VkPipelineCache;
    init_info.DescriptorPool = g_VkDescriptorPool;
    init_info.PipelineInfoMain.RenderPass = g_VkMainWindowData.RenderPass;
    init_info.PipelineInfoMain.Subpass = 0;
    init_info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    init_info.MinImageCount = g_VkMinImageCount;
    init_info.ImageCount = g_VkMainWindowData.ImageCount;
    init_info.Allocator = g_VkAllocator;
    ImGui_ImplVulkan_Init(&init_info);

    g_pOriginalWndProc = (WNDPROC)SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)SubclassWndProc);
    g_Backend = BACKEND_VULKAN;
    printf("[HP-HL ImGui] Backend inicializado com sucesso: Vulkan 1.3 (Nativo Multiplataforma)!\n");
    return true;
}

__declspec(dllexport) bool Hphl_ImGui_InitDX11(void* hwnd) {
    g_hWnd = (HWND)hwnd;
    if (!g_hWnd) return false;
    g_bShouldClose = false;

    DXGI_SWAP_CHAIN_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = g_hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
    D3D_FEATURE_LEVEL featureLevel;
    const D3D_FEATURE_LEVEL featureLevelArray[2] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT res = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, createDeviceFlags, featureLevelArray, 2, D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res != S_OK) return false;

    ID3D11Texture2D* pBackBuffer = NULL;
    if (g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer)) == S_OK) {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, NULL, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }

    ImGui::CreateContext();
    SetupFontsAndStyle();

    ImGui_ImplWin32_Init(g_hWnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    g_pOriginalWndProc = (WNDPROC)SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)SubclassWndProc);
    g_Backend = BACKEND_DX11;
    printf("[HP-HL ImGui] Backend inicializado com sucesso: DirectX 11 (Fallback Windows)!\n");
    return true;
}

static void ApplyWindowIconAndDarkTitlebar(HWND hwnd) {
    if (!hwnd) return;
    // 1. Dark titlebar (Windows 10 1903+ / Windows 11) + matte black caption
    BOOL useDark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &useDark, sizeof(useDark));
    DwmSetWindowAttribute(hwnd, 19 /* legacy pre-20H1 */, &useDark, sizeof(useDark));
    COLORREF captionCol = RGB(10, 10, 10);
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &captionCol, sizeof(captionCol));

    // 2. Aplica o ícone embutido no .exe (RT_GROUP_ICON id 1) na janela GUI,
    //    barra de tarefas e Alt+Tab (tanto 32x32 quanto 16x16).
    HINSTANCE hInst = GetModuleHandleA(NULL);
    HICON hBig = (HICON)LoadImageA(hInst, MAKEINTRESOURCEA(1), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
    HICON hSmall = (HICON)LoadImageA(hInst, MAKEINTRESOURCEA(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    if (!hBig || !hSmall) {
        char exePath[MAX_PATH] = {0};
        if (GetModuleFileNameA(NULL, exePath, MAX_PATH) > 0) {
            HICON exBig = NULL, exSmall = NULL;
            if (ExtractIconExA(exePath, 0, &exBig, &exSmall, 1) > 0) {
                if (!hBig) hBig = exBig;
                if (!hSmall) hSmall = exSmall;
            }
        }
    }
    if (hBig) {
        SendMessageA(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hBig);
        SetClassLongPtrA(hwnd, GCLP_HICON, (LONG_PTR)hBig);
    }
    if (hSmall) {
        SendMessageA(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hSmall);
        SetClassLongPtrA(hwnd, GCLP_HICONSM, (LONG_PTR)hSmall);
    }
}

__declspec(dllexport) bool Hphl_ImGui_Init(void* hwnd) {
    ApplyWindowIconAndDarkTitlebar((HWND)hwnd);
    // Tenta Vulkan primeiro (Cross-platform); se falhar, faz fallback transparente para DX11
    if (Hphl_ImGui_InitVulkan(hwnd)) {
        return true;
    }
    printf("[HP-HL ImGui] Tentando fallback para DirectX 11...\n");
    return Hphl_ImGui_InitDX11(hwnd);
}

__declspec(dllexport) void Hphl_ImGui_Resize(int width, int height) {
    if (width <= 0 || height <= 0) return;

    if (g_Backend == BACKEND_VULKAN) {
        g_VkSwapChainRebuild = true;
    } else if (g_Backend == BACKEND_DX11) {
        if (g_pSwapChain) {
            if (g_mainRenderTargetView) { 
                g_mainRenderTargetView->Release(); 
                g_mainRenderTargetView = NULL; 
            }
            g_pSwapChain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
            ID3D11Texture2D* pBackBuffer = NULL;
            if (g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer)) == S_OK) {
                g_pd3dDevice->CreateRenderTargetView(pBackBuffer, NULL, &g_mainRenderTargetView);
                pBackBuffer->Release();
            }
        }
    }
}

__declspec(dllexport) void Hphl_ImGui_NewFrame() {
    if (g_Backend == BACKEND_VULKAN) {
        if (s_DbgFrameCount < 5) {
            RECT r = {0};
            GetClientRect(g_hWnd, &r);
            printf("[VkDbg] Hphl_ImGui_NewFrame: rebuild=%d, rect=[%ld,%ld,%ld,%ld]\n",
                g_VkSwapChainRebuild ? 1 : 0, r.left, r.top, r.right, r.bottom);
            fflush(stdout);
        }
        if (g_VkSwapChainRebuild) {
            RECT rect;
            GetClientRect(g_hWnd, &rect);
            int w = rect.right - rect.left;
            int h = rect.bottom - rect.top;
            if (w > 0 && h > 0) {
                if (g_VkDevice != VK_NULL_HANDLE) {
                    vkDeviceWaitIdle(g_VkDevice);
                }
                ImGui_ImplVulkanH_CreateOrResizeWindow(g_VkInstance, g_VkPhysicalDevice, g_VkDevice, &g_VkMainWindowData, g_VkQueueFamily, g_VkAllocator, w, h, g_VkMinImageCount, 0);
                g_VkMainWindowData.FrameIndex = 0;
                g_VkSwapChainRebuild = false;
            }
        }
        ImGui_ImplVulkan_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
    } else if (g_Backend == BACKEND_DX11) {
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
    }
}

__declspec(dllexport) void Hphl_ImGui_Render(double r, double g, double b, double a) {
    static int renderCount = 0;
    if (renderCount < 5) {
        printf("[VkDbg] Hphl_ImGui_Render: backend=%d clear=[%.2f,%.2f,%.2f]\n", (int)g_Backend, (float)r, (float)g, (float)b);
        fflush(stdout);
        renderCount++;
    }
    ImGui::Render();
    if (g_Backend == BACKEND_VULKAN) {
        g_VkMainWindowData.ClearValue.color.float32[0] = (float)r;
        g_VkMainWindowData.ClearValue.color.float32[1] = (float)g;
        g_VkMainWindowData.ClearValue.color.float32[2] = (float)b;
        g_VkMainWindowData.ClearValue.color.float32[3] = (float)a;
        VkFrameRender(&g_VkMainWindowData, ImGui::GetDrawData());
    } else if (g_Backend == BACKEND_DX11) {
        const float clear_color[4] = { (float)r, (float)g, (float)b, (float)a };
        if (g_pd3dDeviceContext && g_mainRenderTargetView) {
            g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, NULL);
            g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
            ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        }
    }
}

static void VkUpdatePresentMode(int vsync) {
    if (g_CurrentVSync == vsync) return;
    g_CurrentVSync = vsync;

    VkPresentModeKHR present_modes[3];
    int count = 0;
    if (vsync == 0) {
        present_modes[0] = VK_PRESENT_MODE_IMMEDIATE_KHR;
        present_modes[1] = VK_PRESENT_MODE_MAILBOX_KHR;
        present_modes[2] = VK_PRESENT_MODE_FIFO_KHR;
        count = 3;
    } else {
        present_modes[0] = VK_PRESENT_MODE_FIFO_KHR;
        present_modes[1] = VK_PRESENT_MODE_FIFO_RELAXED_KHR;
        count = 2;
    }

    VkPresentModeKHR selectedMode = ImGui_ImplVulkanH_SelectPresentMode(g_VkPhysicalDevice, g_VkMainWindowData.Surface, present_modes, count);
    if (g_VkMainWindowData.PresentMode != selectedMode) {
        printf("[HP-HL Vulkan] Alterando Swapchain PresentMode de %d para %d (vsync=%d)\n",
               (int)g_VkMainWindowData.PresentMode, (int)selectedMode, vsync);
        g_VkMainWindowData.PresentMode = selectedMode;
        g_VkSwapChainRebuild = true;
    }
}

__declspec(dllexport) void Hphl_ImGui_Present(int vsync) {
    if (g_Backend == BACKEND_VULKAN) {
        VkFramePresent(&g_VkMainWindowData);
        VkUpdatePresentMode(vsync);
    } else if (g_Backend == BACKEND_DX11) {
        if (g_pSwapChain) {
            g_pSwapChain->Present(vsync ? 1 : 0, 0);
        }
    }
}

static int g_CurrentThemeId = 0;

__declspec(dllexport) void Hphl_ImGui_SetTheme(int themeId) {
    g_CurrentThemeId = themeId;
    if (ImGui::GetCurrentContext() == NULL) return;
    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* colors = style.Colors;
    if (themeId == 0) {
        // Monochrome Noir (Preto & Branco) + Highlight Verde do Ícone (#2ACA17 / #2FFF11)
        ImGui::StyleColorsDark();
        colors[ImGuiCol_Text]                 = ImVec4(0.96f, 0.96f, 0.96f, 1.00f);
        colors[ImGuiCol_TextDisabled]         = ImVec4(0.54f, 0.54f, 0.54f, 1.00f);
        colors[ImGuiCol_WindowBg]             = ImVec4(0.035f, 0.035f, 0.035f, 1.00f);
        colors[ImGuiCol_ChildBg]              = ImVec4(0.045f, 0.045f, 0.045f, 1.00f);
        colors[ImGuiCol_PopupBg]              = ImVec4(0.062f, 0.062f, 0.062f, 0.98f);
        colors[ImGuiCol_Border]               = ImVec4(0.18f, 0.18f, 0.18f, 0.92f);
        colors[ImGuiCol_BorderShadow]         = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
        colors[ImGuiCol_FrameBg]              = ImVec4(0.080f, 0.080f, 0.080f, 1.00f);
        colors[ImGuiCol_FrameBgHovered]       = ImVec4(0.135f, 0.135f, 0.135f, 1.00f);
        colors[ImGuiCol_FrameBgActive]        = ImVec4(0.120f, 0.220f, 0.105f, 1.00f);
        colors[ImGuiCol_TitleBg]              = ImVec4(0.038f, 0.038f, 0.038f, 1.00f);
        colors[ImGuiCol_TitleBgActive]        = ImVec4(0.072f, 0.072f, 0.072f, 1.00f);
        colors[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.032f, 0.032f, 0.032f, 0.85f);
        colors[ImGuiCol_MenuBarBg]            = ImVec4(0.040f, 0.040f, 0.040f, 1.00f);
        colors[ImGuiCol_ScrollbarBg]          = ImVec4(0.038f, 0.038f, 0.038f, 0.92f);
        colors[ImGuiCol_ScrollbarGrab]        = ImVec4(0.18f, 0.18f, 0.18f, 0.92f);
        colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.28f, 0.28f, 0.28f, 1.00f);
        colors[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.165f, 0.792f, 0.090f, 1.00f);
        colors[ImGuiCol_CheckMark]            = ImVec4(0.184f, 1.000f, 0.067f, 1.00f);
        colors[ImGuiCol_SliderGrab]           = ImVec4(0.165f, 0.792f, 0.090f, 0.95f);
        colors[ImGuiCol_SliderGrabActive]     = ImVec4(0.184f, 1.000f, 0.067f, 1.00f);
        colors[ImGuiCol_Button]               = ImVec4(0.095f, 0.095f, 0.095f, 1.00f);
        colors[ImGuiCol_ButtonHovered]        = ImVec4(0.165f, 0.165f, 0.165f, 1.00f);
        colors[ImGuiCol_ButtonActive]         = ImVec4(0.130f, 0.520f, 0.075f, 1.00f);
        colors[ImGuiCol_Header]               = ImVec4(0.115f, 0.115f, 0.115f, 0.95f);
        colors[ImGuiCol_HeaderHovered]        = ImVec4(0.130f, 0.260f, 0.105f, 0.90f);
        colors[ImGuiCol_HeaderActive]         = ImVec4(0.165f, 0.792f, 0.090f, 0.85f);
        colors[ImGuiCol_Separator]            = ImVec4(0.17f, 0.17f, 0.17f, 0.85f);
        colors[ImGuiCol_SeparatorHovered]     = ImVec4(0.165f, 0.792f, 0.090f, 0.85f);
        colors[ImGuiCol_SeparatorActive]      = ImVec4(0.184f, 1.000f, 0.067f, 1.00f);
        colors[ImGuiCol_ResizeGrip]           = ImVec4(0.22f, 0.22f, 0.22f, 0.60f);
        colors[ImGuiCol_ResizeGripHovered]    = ImVec4(0.165f, 0.792f, 0.090f, 0.85f);
        colors[ImGuiCol_ResizeGripActive]     = ImVec4(0.184f, 1.000f, 0.067f, 1.00f);
        colors[ImGuiCol_Tab]                  = ImVec4(0.052f, 0.052f, 0.052f, 1.00f);
        colors[ImGuiCol_TabHovered]           = ImVec4(0.140f, 0.240f, 0.115f, 1.00f);
        colors[ImGuiCol_TabActive]            = ImVec4(0.125f, 0.125f, 0.125f, 1.00f);
        colors[ImGuiCol_TabUnfocused]         = ImVec4(0.038f, 0.038f, 0.038f, 1.00f);
        colors[ImGuiCol_TabUnfocusedActive]   = ImVec4(0.082f, 0.082f, 0.082f, 1.00f);
        colors[ImGuiCol_TabSelectedOverline]  = ImVec4(0.165f, 0.792f, 0.090f, 1.00f);
        colors[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(0.165f, 0.792f, 0.090f, 0.45f);
        colors[ImGuiCol_DockingPreview]       = ImVec4(0.165f, 0.792f, 0.090f, 0.55f);
        colors[ImGuiCol_DockingEmptyBg]       = ImVec4(0.020f, 0.020f, 0.020f, 1.00f);
        colors[ImGuiCol_PlotLines]            = ImVec4(0.165f, 0.792f, 0.090f, 1.00f);
        colors[ImGuiCol_PlotLinesHovered]     = ImVec4(0.184f, 1.000f, 0.067f, 1.00f);
        colors[ImGuiCol_PlotHistogram]        = ImVec4(0.165f, 0.792f, 0.090f, 1.00f);
        colors[ImGuiCol_PlotHistogramHovered] = ImVec4(0.184f, 1.000f, 0.067f, 1.00f);
        colors[ImGuiCol_TableHeaderBg]        = ImVec4(0.085f, 0.085f, 0.085f, 1.00f);
        colors[ImGuiCol_TableBorderStrong]    = ImVec4(0.20f, 0.20f, 0.20f, 1.00f);
        colors[ImGuiCol_TableBorderLight]     = ImVec4(0.13f, 0.13f, 0.13f, 1.00f);
        colors[ImGuiCol_TableRowBg]           = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
        colors[ImGuiCol_TableRowBgAlt]        = ImVec4(1.00f, 1.00f, 1.00f, 0.03f);
        colors[ImGuiCol_TextSelectedBg]       = ImVec4(0.165f, 0.792f, 0.090f, 0.35f);
        colors[ImGuiCol_DragDropTarget]       = ImVec4(0.184f, 1.000f, 0.067f, 0.90f);
        colors[ImGuiCol_NavHighlight]         = ImVec4(0.165f, 0.792f, 0.090f, 0.95f);
        colors[ImGuiCol_NavWindowingHighlight]= ImVec4(0.165f, 0.792f, 0.090f, 0.70f);
    } else if (themeId == 1) {
        // Dark Modern
        ImGui::StyleColorsDark();
        colors[ImGuiCol_WindowBg]             = ImVec4(0.12f, 0.12f, 0.14f, 1.00f);
        colors[ImGuiCol_ChildBg]              = ImVec4(0.10f, 0.10f, 0.12f, 1.00f);
        colors[ImGuiCol_PopupBg]              = ImVec4(0.14f, 0.14f, 0.17f, 0.98f);
        colors[ImGuiCol_Border]               = ImVec4(0.24f, 0.24f, 0.28f, 0.75f);
        colors[ImGuiCol_FrameBg]              = ImVec4(0.18f, 0.18f, 0.22f, 1.00f);
        colors[ImGuiCol_FrameBgHovered]       = ImVec4(0.24f, 0.24f, 0.28f, 1.00f);
        colors[ImGuiCol_FrameBgActive]        = ImVec4(0.28f, 0.28f, 0.33f, 1.00f);
        colors[ImGuiCol_TitleBg]              = ImVec4(0.11f, 0.11f, 0.13f, 1.00f);
        colors[ImGuiCol_TitleBgActive]        = ImVec4(0.15f, 0.15f, 0.18f, 1.00f);
        colors[ImGuiCol_MenuBarBg]            = ImVec4(0.14f, 0.14f, 0.16f, 1.00f);
        colors[ImGuiCol_Button]               = ImVec4(0.20f, 0.22f, 0.26f, 1.00f);
        colors[ImGuiCol_ButtonHovered]        = ImVec4(0.26f, 0.30f, 0.38f, 1.00f);
        colors[ImGuiCol_ButtonActive]         = ImVec4(0.16f, 0.45f, 0.78f, 1.00f);
        colors[ImGuiCol_Header]               = ImVec4(0.20f, 0.22f, 0.27f, 1.00f);
        colors[ImGuiCol_HeaderHovered]        = ImVec4(0.26f, 0.28f, 0.34f, 1.00f);
        colors[ImGuiCol_HeaderActive]         = ImVec4(0.18f, 0.45f, 0.75f, 1.00f);
        colors[ImGuiCol_Tab]                  = ImVec4(0.14f, 0.14f, 0.16f, 1.00f);
        colors[ImGuiCol_TabHovered]           = ImVec4(0.24f, 0.26f, 0.32f, 1.00f);
        colors[ImGuiCol_TabActive]            = ImVec4(0.18f, 0.20f, 0.24f, 1.00f);
        colors[ImGuiCol_TabUnfocused]         = ImVec4(0.12f, 0.12f, 0.14f, 1.00f);
        colors[ImGuiCol_TabUnfocusedActive]   = ImVec4(0.15f, 0.16f, 0.18f, 1.00f);
    } else if (themeId == 2) {
        ImGui::StyleColorsLight();
    } else if (themeId == 3) {
        ImGui::StyleColorsClassic();
    } else if (themeId == 4) {
        // Prokion Studio Slate — Profissional, contrastes sutis e acentos refinados
        ImGui::StyleColorsDark();
        colors[ImGuiCol_Text]                 = ImVec4(0.92f, 0.93f, 0.96f, 1.00f);
        colors[ImGuiCol_TextDisabled]         = ImVec4(0.52f, 0.56f, 0.64f, 1.00f);
        colors[ImGuiCol_WindowBg]             = ImVec4(0.082f, 0.090f, 0.106f, 1.00f);
        colors[ImGuiCol_ChildBg]              = ImVec4(0.068f, 0.075f, 0.090f, 1.00f);
        colors[ImGuiCol_PopupBg]              = ImVec4(0.098f, 0.108f, 0.128f, 0.98f);
        colors[ImGuiCol_Border]               = ImVec4(0.20f, 0.225f, 0.275f, 0.80f);
        colors[ImGuiCol_BorderShadow]         = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
        colors[ImGuiCol_FrameBg]              = ImVec4(0.125f, 0.138f, 0.165f, 1.00f);
        colors[ImGuiCol_FrameBgHovered]       = ImVec4(0.170f, 0.190f, 0.230f, 1.00f);
        colors[ImGuiCol_FrameBgActive]        = ImVec4(0.205f, 0.235f, 0.290f, 1.00f);
        colors[ImGuiCol_TitleBg]              = ImVec4(0.064f, 0.070f, 0.084f, 1.00f);
        colors[ImGuiCol_TitleBgActive]        = ImVec4(0.095f, 0.108f, 0.132f, 1.00f);
        colors[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.060f, 0.065f, 0.078f, 0.85f);
        colors[ImGuiCol_MenuBarBg]            = ImVec4(0.062f, 0.068f, 0.082f, 1.00f);
        colors[ImGuiCol_ScrollbarBg]          = ImVec4(0.060f, 0.066f, 0.078f, 0.90f);
        colors[ImGuiCol_ScrollbarGrab]        = ImVec4(0.22f, 0.25f, 0.30f, 0.90f);
        colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.30f, 0.34f, 0.42f, 1.00f);
        colors[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.24f, 0.62f, 0.88f, 1.00f);
        colors[ImGuiCol_CheckMark]            = ImVec4(0.30f, 0.78f, 1.00f, 1.00f);
        colors[ImGuiCol_SliderGrab]           = ImVec4(0.28f, 0.72f, 0.96f, 0.95f);
        colors[ImGuiCol_SliderGrabActive]     = ImVec4(0.40f, 0.84f, 1.00f, 1.00f);
        colors[ImGuiCol_Button]               = ImVec4(0.145f, 0.162f, 0.195f, 1.00f);
        colors[ImGuiCol_ButtonHovered]        = ImVec4(0.200f, 0.228f, 0.280f, 1.00f);
        colors[ImGuiCol_ButtonActive]         = ImVec4(0.180f, 0.500f, 0.780f, 1.00f);
        colors[ImGuiCol_Header]               = ImVec4(0.140f, 0.160f, 0.198f, 0.95f);
        colors[ImGuiCol_HeaderHovered]        = ImVec4(0.195f, 0.230f, 0.290f, 1.00f);
        colors[ImGuiCol_HeaderActive]         = ImVec4(0.180f, 0.460f, 0.740f, 1.00f);
        colors[ImGuiCol_Separator]            = ImVec4(0.20f, 0.225f, 0.275f, 0.75f);
        colors[ImGuiCol_SeparatorHovered]     = ImVec4(0.28f, 0.68f, 0.95f, 0.85f);
        colors[ImGuiCol_SeparatorActive]      = ImVec4(0.32f, 0.78f, 1.00f, 1.00f);
        colors[ImGuiCol_Tab]                  = ImVec4(0.088f, 0.098f, 0.118f, 1.00f);
        colors[ImGuiCol_TabHovered]           = ImVec4(0.180f, 0.210f, 0.265f, 1.00f);
        colors[ImGuiCol_TabActive]            = ImVec4(0.145f, 0.175f, 0.225f, 1.00f);
        colors[ImGuiCol_TabUnfocused]         = ImVec4(0.072f, 0.080f, 0.096f, 1.00f);
        colors[ImGuiCol_TabUnfocusedActive]   = ImVec4(0.112f, 0.128f, 0.158f, 1.00f);
        colors[ImGuiCol_DockingPreview]       = ImVec4(0.25f, 0.70f, 0.98f, 0.60f);
        colors[ImGuiCol_DockingEmptyBg]       = ImVec4(0.055f, 0.060f, 0.072f, 1.00f);
    }
}

__declspec(dllexport) void Hphl_ImGui_Shutdown() {
    if (g_hWnd && g_pOriginalWndProc) {
        SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)g_pOriginalWndProc);
        g_pOriginalWndProc = NULL;
    }

    if (g_Backend == BACKEND_VULKAN) {
        if (g_VkDevice != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(g_VkDevice);
            ImGui_ImplVulkan_Shutdown();
            ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            ImGui_ImplVulkanH_DestroyWindow(g_VkInstance, g_VkDevice, &g_VkMainWindowData, g_VkAllocator);
            vkDestroyDescriptorPool(g_VkDevice, g_VkDescriptorPool, g_VkAllocator);
            vkDestroyDevice(g_VkDevice, g_VkAllocator);
            if (g_VkDebugMessenger != VK_NULL_HANDLE) {
                auto pfnDestroyDbg = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(g_VkInstance, "vkDestroyDebugUtilsMessengerEXT");
                if (pfnDestroyDbg) pfnDestroyDbg(g_VkInstance, g_VkDebugMessenger, g_VkAllocator);
                g_VkDebugMessenger = VK_NULL_HANDLE;
            }
            vkDestroyInstance(g_VkInstance, g_VkAllocator);
            g_VkDevice = VK_NULL_HANDLE;
            g_VkInstance = VK_NULL_HANDLE;
        }
    } else if (g_Backend == BACKEND_DX11) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();

        if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = NULL; }
        if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = NULL; }
        if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = NULL; }
        if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = NULL; }
    }
    g_Backend = BACKEND_NONE;
}

// ==== HP-HL ImGui API Wrappers ====

__declspec(dllexport) bool Hphl_igBegin(const char* name, int flags) {
    return ImGui::Begin(name, NULL, flags);
}

__declspec(dllexport) bool Hphl_igBeginClosable(const char* name, bool* p_open, int flags) {
    return ImGui::Begin(name, p_open, flags);
}

__declspec(dllexport) void Hphl_igEnd() {
    ImGui::End();
}

__declspec(dllexport) bool Hphl_igBeginChild(const char* id, double sizeX, double sizeY, bool border, int flags) {
    return ImGui::BeginChild(id, ImVec2((float)sizeX, (float)sizeY), border, flags);
}

__declspec(dllexport) void Hphl_igEndChild() {
    ImGui::EndChild();
}

__declspec(dllexport) bool Hphl_igButton(const char* label, double sizeX, double sizeY) {
    return ImGui::Button(label, ImVec2((float)sizeX, (float)sizeY));
}

__declspec(dllexport) bool Hphl_igSmallButton(const char* label) {
    return ImGui::SmallButton(label);
}

__declspec(dllexport) void Hphl_igText(const char* text) {
    ImGui::TextUnformatted(text ? text : "");
}

__declspec(dllexport) void Hphl_igTextColored(double r, double g, double b, double a, const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4((float)r, (float)g, (float)b, (float)a));
    ImGui::TextUnformatted(text ? text : "");
    ImGui::PopStyleColor();
}

__declspec(dllexport) void Hphl_igTextDisabled(const char* text) {
    ImGui::TextDisabled("%s", text ? text : "");
}

__declspec(dllexport) bool Hphl_igBeginMainMenuBar() {
    return ImGui::BeginMainMenuBar();
}

__declspec(dllexport) void Hphl_igEndMainMenuBar() {
    ImGui::EndMainMenuBar();
}

__declspec(dllexport) bool Hphl_igBeginMenuBar() {
    return ImGui::BeginMenuBar();
}

__declspec(dllexport) void Hphl_igEndMenuBar() {
    ImGui::EndMenuBar();
}

__declspec(dllexport) bool Hphl_igBeginMenu(const char* label, bool enabled) {
    return ImGui::BeginMenu(label, enabled);
}

__declspec(dllexport) void Hphl_igEndMenu() {
    ImGui::EndMenu();
}

__declspec(dllexport) bool Hphl_igMenuItem(const char* label, const char* shortcut, bool selected, bool enabled) {
    return ImGui::MenuItem(label, shortcut, selected, enabled);
}

__declspec(dllexport) void Hphl_igSeparator() {
    ImGui::Separator();
}

__declspec(dllexport) void Hphl_igSameLine(double offset, double spacing) {
    ImGui::SameLine((float)offset, (float)spacing);
}

__declspec(dllexport) void Hphl_igSpacing() {
    ImGui::Spacing();
}

__declspec(dllexport) void Hphl_igIndent(double w) {
    ImGui::Indent((float)w);
}

__declspec(dllexport) void Hphl_igUnindent(double w) {
    ImGui::Unindent((float)w);
}

__declspec(dllexport) bool Hphl_igSelectable(const char* label, bool selected) {
    return ImGui::Selectable(label, selected);
}

__declspec(dllexport) bool Hphl_igCollapsingHeader(const char* label, int flags) {
    return ImGui::CollapsingHeader(label, flags);
}

__declspec(dllexport) void Hphl_igSetNextWindowPos(double posX, double posY, int cond) {
    ImGui::SetNextWindowPos(ImVec2((float)posX, (float)posY), cond);
}

__declspec(dllexport) void Hphl_igSetNextWindowSize(double sizeX, double sizeY, int cond) {
    ImGui::SetNextWindowSize(ImVec2((float)sizeX, (float)sizeY), cond);
}

__declspec(dllexport) void Hphl_igSetNextItemWidth(double item_width) {
    ImGui::SetNextItemWidth((float)item_width);
}

__declspec(dllexport) void Hphl_igPushItemWidth(double item_width) {
    ImGui::PushItemWidth((float)item_width);
}

__declspec(dllexport) void Hphl_igPopItemWidth() {
    ImGui::PopItemWidth();
}

static bool g_ResetDockLayoutNeeded = false;

__declspec(dllexport) void Hphl_igResetDockLayout() {
    g_ResetDockLayoutNeeded = true;
}

__declspec(dllexport) void Hphl_igDockSpaceWithDefaultLayout(const char* dockspace_name) {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGuiID dockspace_id = ImGui::GetID(dockspace_name ? dockspace_name : "HphlMainDockSpace");

    ImVec2 workPos = viewport->WorkPos;
    ImVec2 workSize = viewport->WorkSize;
    const float statusBarHeight = 24.0f;
    if (workSize.y > statusBarHeight) {
        workSize.y -= statusBarHeight;
    }

    ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockspace_id);
    if (g_ResetDockLayoutNeeded || node == NULL) {
        g_ResetDockLayoutNeeded = false;
        ImGui::DockBuilderRemoveNode(dockspace_id);
        ImGui::DockBuilderAddNode(dockspace_id, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodePos(dockspace_id, workPos);
        ImGui::DockBuilderSetNodeSize(dockspace_id, workSize);

        ImGuiID dock_main = dockspace_id;
        ImGuiID dock_toolbar = 0;
        ImGuiID dock_bottom = 0;
        ImGuiID dock_left = 0;

        // Split top for Toolbar
        ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Up, 0.055f, &dock_toolbar, &dock_main);
        // Split bottom 28% for Terminal
        ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Down, 0.28f, &dock_bottom, &dock_main);
        // Split left 20% for File Explorer
        ImGui::DockBuilderSplitNode(dock_main, ImGuiDir_Left, 0.20f, &dock_left, &dock_main);

        ImGuiDockNode* toolbar_node = ImGui::DockBuilderGetNode(dock_toolbar);
        if (toolbar_node) {
            toolbar_node->LocalFlags |= ImGuiDockNodeFlags_NoTabBar;
        }

        ImGui::DockBuilderDockWindow("Barra de Ferramentas###HphlToolbarWindow", dock_toolbar);
        ImGui::DockBuilderDockWindow("Explorador de Arquivos###HphlExplorerWindow", dock_left);
        ImGui::DockBuilderDockWindow("Editor de Código###HphlEditorWindow", dock_main);
        ImGui::DockBuilderDockWindow("Terminal Integrado###HphlBottomPanelWindow", dock_bottom);

        ImGui::DockBuilderFinish(dockspace_id);
    }

    ImGui::SetNextWindowPos(workPos);
    ImGui::SetNextWindowSize(workSize);
    ImGui::SetNextWindowViewport(viewport->ID);

    ImGuiWindowFlags host_window_flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                         ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus |
                                         ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::Begin("##HphlDockHost", NULL, host_window_flags);
    ImGui::PopStyleVar(3);

    ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::End();
}

__declspec(dllexport) void Hphl_igDockSpaceOverViewport() {
    ImGui::DockSpaceOverViewport(0, ImGui::GetMainViewport());
}

__declspec(dllexport) void Hphl_igShowDemoWindow(bool* p_open) {
    ImGui::ShowDemoWindow(p_open);
}

__declspec(dllexport) void Hphl_igSetScrollHereY(double center_y_ratio) {
    ImGui::SetScrollHereY((float)center_y_ratio);
}

__declspec(dllexport) double Hphl_igGetScrollY() {
    return (double)ImGui::GetScrollY();
}

__declspec(dllexport) double Hphl_igGetScrollMaxY() {
    return (double)ImGui::GetScrollMaxY();
}

__declspec(dllexport) bool Hphl_igBeginTabBar(const char* str_id, int flags) {
    return ImGui::BeginTabBar(str_id, flags);
}

__declspec(dllexport) void Hphl_igEndTabBar() {
    ImGui::EndTabBar();
}

// p_open e um bool* cru (endereco de um flag de "aberto"). A IDE (EditorView
// e BottomPanelView) chama este extern direto passando o endereco do flag de
// cada aba, e `null` quando a aba nao tem botao de fechar - por isso o
// wrapper publico expoe ptr e nao um slot.
__declspec(dllexport) bool Hphl_igBeginTabItem(const char* label, bool* p_open, int flags) {
    return ImGui::BeginTabItem(label, p_open, flags);
}

__declspec(dllexport) void Hphl_igEndTabItem() {
    ImGui::EndTabItem();
}

__declspec(dllexport) double Hphl_igGetWindowWidth() {
    return (double)ImGui::GetWindowWidth();
}

__declspec(dllexport) double Hphl_igGetWindowHeight() {
    return (double)ImGui::GetWindowHeight();
}

__declspec(dllexport) double Hphl_igGetContentRegionAvailX() {
    return (double)ImGui::GetContentRegionAvail().x;
}

__declspec(dllexport) double Hphl_igGetContentRegionAvailY() {
    return (double)ImGui::GetContentRegionAvail().y;
}

__declspec(dllexport) void Hphl_igColumns(int count, const char* id, bool border) {
    ImGui::Columns(count, id, border);
}

__declspec(dllexport) void Hphl_igNextColumn() {
    ImGui::NextColumn();
}

__declspec(dllexport) bool Hphl_igTreeNode(const char* label) {
    return ImGui::TreeNode(label);
}

__declspec(dllexport) void Hphl_igTreePop() {
    ImGui::TreePop();
}

__declspec(dllexport) void Hphl_igPushStyleColor(int idx, double r, double g, double b, double a) {
    ImGui::PushStyleColor(idx, ImVec4((float)r, (float)g, (float)b, (float)a));
}

__declspec(dllexport) void Hphl_igPopStyleColor(int count) {
    ImGui::PopStyleColor(count);
}

__declspec(dllexport) bool Hphl_igTreeNodeEx(const char* label, int flags) {
    return ImGui::TreeNodeEx(label ? label : "", flags);
}

__declspec(dllexport) void Hphl_igPushStyleVar1f(int idx, double val) {
    ImGui::PushStyleVar((ImGuiStyleVar)idx, (float)val);
}

__declspec(dllexport) void Hphl_igPushStyleVar2f(int idx, double valX, double valY) {
    ImGui::PushStyleVar((ImGuiStyleVar)idx, ImVec2((float)valX, (float)valY));
}

__declspec(dllexport) void Hphl_igPopStyleVar(int count) {
    ImGui::PopStyleVar(count);
}

__declspec(dllexport) bool Hphl_igBeginStatusBar() {
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    if (viewport == NULL) return false;

    const float statusBarHeight = 24.0f;
    float posX = viewport->Pos.x;
    float posY = viewport->Pos.y + viewport->Size.y - statusBarHeight;
    float sizeX = viewport->Size.x;
    float sizeY = statusBarHeight;

    ImGui::SetNextWindowPos(ImVec2(posX, posY), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(sizeX, sizeY), ImGuiCond_Always);
    ImGui::SetNextWindowViewport(viewport->ID);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                             ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 3.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.06f, 0.06f, 0.08f, 1.0f));

    return ImGui::Begin("##HphlMainStatusBar", NULL, flags);
}

__declspec(dllexport) void Hphl_igEndStatusBar() {
    ImGui::End();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);
}

// ==== InputText & Modal Helpers ====
static char g_InputTextBuffers[128][1024];
static bool g_BoolStates[128];

__declspec(dllexport) bool Hphl_igInputText(const char* label, int buf_id, int flags) {
    if (buf_id < 0 || buf_id >= 128) return false;
    return ImGui::InputText(label, g_InputTextBuffers[buf_id], sizeof(g_InputTextBuffers[buf_id]), flags);
}

__declspec(dllexport) bool Hphl_igInputTextWithHint(const char* label, const char* hint, int buf_id, int flags) {
    if (buf_id < 0 || buf_id >= 128) return false;
    return ImGui::InputTextWithHint(label, hint ? hint : "", g_InputTextBuffers[buf_id], sizeof(g_InputTextBuffers[buf_id]), flags);
}

__declspec(dllexport) const char* Hphl_igGetInputText(int buf_id) {
    if (buf_id < 0 || buf_id >= 128) return "";
    return g_InputTextBuffers[buf_id];
}

__declspec(dllexport) void Hphl_igSetInputText(int buf_id, const char* text) {
    if (buf_id < 0 || buf_id >= 128) return;
    strncpy(g_InputTextBuffers[buf_id], text ? text : "", sizeof(g_InputTextBuffers[buf_id]) - 1);
    g_InputTextBuffers[buf_id][sizeof(g_InputTextBuffers[buf_id]) - 1] = '\0';
}

__declspec(dllexport) bool Hphl_igCheckboxSlot(const char* label, int slot) {
    if (slot < 0 || slot >= 128) return false;
    return ImGui::Checkbox(label, &g_BoolStates[slot]);
}

__declspec(dllexport) bool Hphl_igGetBoolSlot(int slot) {
    if (slot < 0 || slot >= 128) return false;
    return g_BoolStates[slot];
}

__declspec(dllexport) void Hphl_igSetBoolSlot(int slot, bool val) {
    if (slot < 0 || slot >= 128) return;
    g_BoolStates[slot] = val;
}

__declspec(dllexport) void Hphl_igOpenPopup(const char* str_id, int flags) {
    ImGui::OpenPopup(str_id, flags);
}

__declspec(dllexport) bool Hphl_igBeginPopupModal(const char* name, int flags) {
    return ImGui::BeginPopupModal(name, NULL, flags);
}

__declspec(dllexport) bool Hphl_igBeginPopupModalClosable(const char* name, int slot, int flags) {
    if (slot < 0 || slot >= 128) return ImGui::BeginPopupModal(name, NULL, flags);
    return ImGui::BeginPopupModal(name, &g_BoolStates[slot], flags);
}

__declspec(dllexport) void Hphl_igEndPopup() {
    ImGui::EndPopup();
}

__declspec(dllexport) void Hphl_igCloseCurrentPopup() {
    ImGuiContext& g = *GImGui;
    if (g.OpenPopupStack.Size > 0) {
        ImGui::ClosePopupToLevel(g.OpenPopupStack.Size - 1, true);
    } else {
        ImGui::CloseCurrentPopup();
    }
}

__declspec(dllexport) void Hphl_igSetKeyboardFocusHere(int offset) {
    ImGui::SetKeyboardFocusHere(offset);
}

__declspec(dllexport) bool Hphl_igIsItemClicked(int mouse_button) {
    return ImGui::IsItemClicked(mouse_button);
}

__declspec(dllexport) bool Hphl_igIsKeyPressed(int key, bool repeat) {
    if (key < ImGuiKey_NamedKey_BEGIN || key >= ImGuiKey_NamedKey_END) return false;
    return ImGui::IsKeyPressed((ImGuiKey)key, repeat);
}

__declspec(dllexport) void Hphl_igSetTooltip(const char* text) {
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text ? text : "");
    }
}

__declspec(dllexport) bool Hphl_igRadioButton(const char* label, bool active) {
    return ImGui::RadioButton(label ? label : "", active);
}

__declspec(dllexport) bool Hphl_igBeginPopupContextItem(const char* str_id, int popup_flags) {
    return ImGui::BeginPopupContextItem(str_id, popup_flags);
}

__declspec(dllexport) bool Hphl_igIsMouseDoubleClicked(int button) {
    return ImGui::IsMouseDoubleClicked((ImGuiMouseButton)button);
}

__declspec(dllexport) void Hphl_igDummy(double width, double height) {
    ImGui::Dummy(ImVec2((float)width, (float)height));
}

// Wrappers de cursor/conteúdo: chamar ig* diretamente do HP-HL não funciona
// porque o cimgui passa o ImGuiContext* como primeiro argumento.
__declspec(dllexport) void Hphl_igSetCursorPosX(double x) {
    ImGui::SetCursorPosX((float)x);
}

__declspec(dllexport) void Hphl_igSetCursorPosY(double y) {
    ImGui::SetCursorPosY((float)y);
}

__declspec(dllexport) double Hphl_igGetCursorPosX() {
    return (double)ImGui::GetCursorPosX();
}

__declspec(dllexport) double Hphl_igGetCursorPosY() {
    return (double)ImGui::GetCursorPosY();
}

__declspec(dllexport) bool Hphl_igGetKeyCtrl() {
    return ImGui::GetIO().KeyCtrl || ((GetKeyState(VK_CONTROL) & 0x8000) != 0);
}

__declspec(dllexport) bool Hphl_igGetKeyShift() {
    return ImGui::GetIO().KeyShift || ((GetKeyState(VK_SHIFT) & 0x8000) != 0);
}

__declspec(dllexport) bool Hphl_igGetKeyAlt() {
    return ImGui::GetIO().KeyAlt || ((GetKeyState(VK_MENU) & 0x8000) != 0);
}

__declspec(dllexport) double Hphl_igCalcTextSizeX(const char* text) {
    if (!text || text[0] == '\0') return 0.0;
    ImVec2 sz = ImGui::CalcTextSize(text);
    return (double)sz.x;
}


__declspec(dllexport) const char* Hphl_RiIcon(const char* name) {
    if (!name) return "";
    if (strcmp(name, "play") == 0) return "\xEF\x80\x8A";          // ri-play-fill
    if (strcmp(name, "hammer") == 0) return "\xEE\xB7\xAE";        // ri-hammer-fill
    if (strcmp(name, "terminal") == 0) return "\xEF\x87\xB5";      // ri-terminal-box-fill
    if (strcmp(name, "search") == 0) return "\xEF\x83\x91";        // ri-search-line
    if (strcmp(name, "palette") == 0) return "\xEE\xBF\x84";       // ri-palette-fill
    if (strcmp(name, "settings") == 0) return "\xEF\x83\xA5";      // ri-settings-3-fill
    if (strcmp(name, "cpu") == 0) return "\xEE\xAF\xB0";           // ri-cpu-line
    if (strcmp(name, "file") == 0) return "\xEE\xB3\x90";          // ri-file-code-fill
    if (strcmp(name, "file_add") == 0) return "\xEE\xB3\x88";      // ri-file-add-fill
    if (strcmp(name, "folder") == 0) return "\xEE\xB5\xA1";        // ri-folder-fill
    if (strcmp(name, "folder_add") == 0) return "\xEE\xB5\x99";    // ri-folder-add-fill
    if (strcmp(name, "git") == 0) return "\xEE\xB6\xBC";           // ri-git-branch-fill
    if (strcmp(name, "refresh") == 0) return "\xEF\x81\xA4";       // ri-refresh-line
    if (strcmp(name, "save") == 0) return "\xEF\x82\xB2";          // ri-save-fill
    if (strcmp(name, "add") == 0) return "\xEE\xA8\x92";           // ri-add-fill
    if (strcmp(name, "close") == 0) return "\xEE\xAE\x99";         // ri-close-line
    if (strcmp(name, "error") == 0) return "\xEE\xB2\xA0";         // ri-error-warning-fill
    if (strcmp(name, "package") == 0) return "\xEF\x8B\xB4";       // ri-box-3-fill
    if (strcmp(name, "bug") == 0) return "\xEE\xAC\x86";           // ri-bug-fill
    if (strcmp(name, "check") == 0) return "\xEE\xAD\xBA";         // ri-check-line
    return "";
}

static char g_folderDialogResult[1024] = {0};

__declspec(dllexport) const char* Hphl_OpenFolderDialog() {
    g_folderDialogResult[0] = '\0';
    BROWSEINFOA bi = {0};
    bi.hwndOwner = g_hWnd;
    bi.lpszTitle = "Selecionar Pasta do Projeto - HP-HL IDE";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderA(&bi);
    if (pidl) {
        SHGetPathFromIDListA(pidl, g_folderDialogResult);
        CoTaskMemFree(pidl);
    }
    return g_folderDialogResult;
}

static char g_fileDialogResult[1024] = {0};

// CLSID_FileOpenDialog e IID_IFileOpenDialog em vez das macros, para não
// depender das libs de UUID no link.
static const CLSID kClsidFileOpenDialog = {
    0xd57c7288, 0xd4ad, 0x4768, { 0xbe, 0x02, 0x9d, 0x49, 0x6c, 0x89, 0x57, 0xf4 }
};
static const IID kIidFileOpenDialog = {
    0xd57c7288, 0xd4ad, 0x4768, { 0xbe, 0x02, 0x9d, 0x49, 0x6c, 0x89, 0x57, 0xf4 }
};

// Diálogo "Abrir arquivo" da IDE (Common Item Dialog do Windows).
// Filtra .hphl, como o "Open File" do Visual Studio.
__declspec(dllexport) const char* Hphl_OpenFileDialog() {
    g_fileDialogResult[0] = '\0';

    IFileOpenDialog* pDialog = NULL;
    HRESULT hr = CoCreateInstance(kClsidFileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&pDialog));
    if (FAILED(hr) || !pDialog) return g_fileDialogResult;

    // Filtro: fontes HP-HL; "Todos os arquivos" como alternativa.
    static const COMDLG_FILTERSPEC filters[] = {
        { L"Codigo HP-HL", L"*.hphl" },
        { L"Todos os arquivos", L"*.*" }
    };
    pDialog->SetFileTypes(ARRAYSIZE(filters), filters);
    pDialog->SetTitle(L"Abrir Arquivo - HP-HL IDE");
    pDialog->SetOptions(FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT | FOS_PATHMUSTEXIST);

    // Deriva a pasta do arquivo aberto na sessão anterior (arquivos recentes).
    if (g_hWnd) {
        IShellItem* pFolder = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(L".", NULL, IID_PPV_ARGS(&pFolder))) && pFolder) {
            pDialog->SetFolder(pFolder);
            pFolder->Release();
        }
    }

    if (SUCCEEDED(pDialog->Show(g_hWnd))) {
        IShellItemArray* pItems = NULL;
        if (SUCCEEDED(pDialog->GetResults(&pItems)) && pItems) {
            DWORD count = 0;
            pItems->GetCount(&count);
            if (count > 0) {
                IShellItem* pItem = NULL;
                if (SUCCEEDED(pItems->GetItemAt(0, &pItem)) && pItem) {
                    PWSTR wpath = NULL;
                    if (SUCCEEDED(pItem->GetDisplayName(SIGDN_FILESYSPATH, &wpath)) && wpath) {
                        WideCharToMultiByte(CP_UTF8, 0, wpath, -1, g_fileDialogResult,
                                            (int)sizeof(g_fileDialogResult), NULL, NULL);
                        CoTaskMemFree(wpath);
                    }
                    pItem->Release();
                }
            }
            pItems->Release();
        }
    }

    pDialog->Release();
    return g_fileDialogResult;
}

__declspec(dllexport) void Hphl_igSetWindowFontScale(double scale) {
    ImGui::SetWindowFontScale((float)scale);
}

struct HphlProcessInfo {
    HANDLE hProcess;
    HANDLE hThread;
    DWORD dwProcessId;
    DWORD dwThreadId;
    int exitCode;
    bool isRunning;
    uint64_t startTimeMs;
};

__declspec(dllexport) void* Hphl_ProcessStart(const char* commandLine, const char* workingDir) {
    if (!commandLine || !*commandLine) return NULL;

    HphlProcessInfo* info = new HphlProcessInfo();
    memset(info, 0, sizeof(HphlProcessInfo));

    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    char* cmdCopy = _strdup(commandLine);
    BOOL success = CreateProcessA(
        NULL,
        cmdCopy,
        NULL,
        NULL,
        FALSE,
        CREATE_NO_WINDOW,
        NULL,
        (workingDir && *workingDir) ? workingDir : NULL,
        &si,
        &pi
    );
    free(cmdCopy);

    if (!success) {
        delete info;
        return NULL;
    }

    info->hProcess = pi.hProcess;
    info->hThread = pi.hThread;
    info->dwProcessId = pi.dwProcessId;
    info->dwThreadId = pi.dwThreadId;
    info->isRunning = true;
    info->startTimeMs = GetTickCount64();

    return info;
}

__declspec(dllexport) int Hphl_ProcessIsRunning(void* handle) {
    if (!handle) return 0;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    if (!info->isRunning) return 0;

    DWORD exitCode = 0;
    if (GetExitCodeProcess(info->hProcess, &exitCode)) {
        if (exitCode == STILL_ACTIVE) {
            return 1;
        } else {
            info->exitCode = (int)exitCode;
            info->isRunning = false;
            return 0;
        }
    }
    info->isRunning = false;
    return 0;
}

__declspec(dllexport) int Hphl_ProcessGetExitCode(void* handle) {
    if (!handle) return -1;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    return info->exitCode;
}

__declspec(dllexport) int Hphl_ProcessGetPid(void* handle) {
    if (!handle) return 0;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    return (int)info->dwProcessId;
}

__declspec(dllexport) double Hphl_ProcessGetCpuMs(void* handle) {
    if (!handle) return 0;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    FILETIME ftCreate, ftExit, ftKernel, ftUser;
    if (GetProcessTimes(info->hProcess, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
        ULARGE_INTEGER kTime, uTime;
        kTime.LowPart = ftKernel.dwLowDateTime;
        kTime.HighPart = ftKernel.dwHighDateTime;
        uTime.LowPart = ftUser.dwLowDateTime;
        uTime.HighPart = ftUser.dwHighDateTime;
        return (double)(kTime.QuadPart + uTime.QuadPart) / 10000.0;
    }
    return (double)(GetTickCount64() - info->startTimeMs);
}

__declspec(dllexport) double Hphl_ProcessGetMemKb(void* handle) {
    if (!handle) return 0;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(info->hProcess, &pmc, sizeof(pmc))) {
        return (double)(pmc.WorkingSetSize / 1024);
    }
    return 0;
}

__declspec(dllexport) double Hphl_ProcessGetElapsedMs(void* handle) {
    if (!handle) return 0;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    return (double)(GetTickCount64() - info->startTimeMs);
}

__declspec(dllexport) void Hphl_ProcessTerminate(void* handle) {
    if (!handle) return;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    if (info->isRunning && info->hProcess) {
        TerminateProcess(info->hProcess, 1);
        info->isRunning = false;
    }
}

__declspec(dllexport) void Hphl_ProcessClose(void* handle) {
    if (!handle) return;
    HphlProcessInfo* info = (HphlProcessInfo*)handle;
    if (info->hThread) CloseHandle(info->hThread);
    if (info->hProcess) CloseHandle(info->hProcess);
    delete info;
}

// ===========================================================================
// Editor de jogo: numericos, cor, tabelas, combos, drag & drop, IDs e status
// ===========================================================================
// O binding nasceu em torno da IDE (janelas, menus, arvore, CodeEditor) e
// nao cobria o que um editor de cena precisa. O padrao daqui e o mesmo dos
// widgets ja existentes:
//
//   * numericos e IMEDIATOS (ImGui e immediate mode): o valor entra como
//     argumento e volta como retorno. Nao ha estado no shim, entao nao ha
//     risco de o slot do shim divergir do valor real do objeto - importante
//     quando o Inspector reflete um objeto que o usuario pode editar por
//     outro caminho (undo, script, multiplayer).
//   * PushID e obrigatorio antes de usar numericos dentro de loop: sem ele o
//     ImGui identifica o widget pelo label e duas linhas com o mesmo label
//     compartilham estado (arraste phantom, cursor de texto cruzado).
//   * cores e ponteiros para 4 doubles, para nao depender de struct FFI.

__declspec(dllexport) void Hphl_igPushID(const char* id) {
    ImGui::PushID(id ? id : "");
}

__declspec(dllexport) void Hphl_igPopID() {
    ImGui::PopID();
}

// --- numericos: valor entra, valor volta ---------------------------------
// v = value antes da chamada, s�� o ImGui move durante o frame. Devolver
// apenas `changed ? v : value` mantem a fonte da verdade do lado do HP-HL.

__declspec(dllexport) double Hphl_igDragFloat(const char* label, double value, double vmin, double vmax, double speed, const char* fmt) {
    static float v;   // ImGui 1.92 usa float* nos widgets float
    v = (float)value;
    if (ImGui::DragFloat(label, &v, (float)speed, (float)vmin, (float)vmax, fmt ? fmt : "%.3f")) return (double)v;
    return value;
}

__declspec(dllexport) int Hphl_igDragInt(const char* label, int value, int vmin, int vmax, double speed) {
    static int v;
    v = value;
    if (ImGui::DragInt(label, &v, (float)speed, vmin, vmax)) return v;
    return value;
}

__declspec(dllexport) double Hphl_igSliderFloat(const char* label, double value, double vmin, double vmax, const char* fmt) {
    static float v;
    v = (float)value;
    if (ImGui::SliderFloat(label, &v, (float)vmin, (float)vmax, fmt ? fmt : "%.3f")) return (double)v;
    return value;
}

__declspec(dllexport) int Hphl_igSliderInt(const char* label, int value, int vmin, int vmax) {
    static int v;
    v = value;
    if (ImGui::SliderInt(label, &v, vmin, vmax)) return v;
    return value;
}

__declspec(dllexport) double Hphl_igInputFloat(const char* label, double value, double step, const char* fmt) {
    static float v;
    v = (float)value;
    if (ImGui::InputFloat(label, &v, (float)step, 0.0f, fmt ? fmt : "%.3f")) return (double)v;
    return value;
}

__declspec(dllexport) int Hphl_igInputInt(const char* label, int value, int step) {
    static int v;
    v = value;
    if (ImGui::InputInt(label, &v, step, 0, 0)) return v;
    return value;
}

// --- cor: ponteiro para 4 doubles ----------------------------------------
// rgba[0..3] = r,g,b,a em 0..1. Escreve de volta no mesmo buffer, entao o
// HP-HL le o resultado direto do seu proprio array depois da chamada.

__declspec(dllexport) bool Hphl_igColorEdit4(const char* label, double* rgba, int flags) {
    if (!rgba) return false;
    float c[4] = { (float)rgba[0], (float)rgba[1], (float)rgba[2], (float)rgba[3] };
    if (!ImGui::ColorEdit4(label, c, flags)) return false;
    rgba[0] = c[0]; rgba[1] = c[1]; rgba[2] = c[2]; rgba[3] = c[3];
    return true;
}

__declspec(dllexport) bool Hphl_igColorEdit3(const char* label, double* rgb, int flags) {
    if (!rgb) return false;
    float c[4] = { (float)rgb[0], (float)rgb[1], (float)rgb[2], 1.0f };
    if (!ImGui::ColorEdit3(label, c, flags)) return false;
    rgb[0] = c[0]; rgb[1] = c[1]; rgb[2] = c[2];
    return true;
}

__declspec(dllexport) bool Hphl_igColorPicker4(const char* label, double* rgba, int flags) {
    if (!rgba) return false;
    float c[4] = { (float)rgba[0], (float)rgba[1], (float)rgba[2], (float)rgba[3] };
    if (!ImGui::ColorPicker4(label, c, flags, nullptr)) return false;
    rgba[0] = c[0]; rgba[1] = c[1]; rgba[2] = c[2]; rgba[3] = c[3];
    return true;
}

// --- tabelas: grid de asset manager e listagens --------------------------

__declspec(dllexport) bool Hphl_igBeginTable(const char* id, int columns, int flags) {
    return ImGui::BeginTable(id ? id : "##table", columns, flags);
}

__declspec(dllexport) void Hphl_igEndTable() {
    ImGui::EndTable();
}

__declspec(dllexport) bool Hphl_igTableNextColumn() {
    return ImGui::TableNextColumn();
}

// TableNextRow() e void no ImGui 1.92 (antes devolvia bool).
__declspec(dllexport) void Hphl_igTableNextRow() {
    ImGui::TableNextRow();
}

__declspec(dllexport) void Hphl_igTableHeadersRow() {
    ImGui::TableHeadersRow();
}

__declspec(dllexport) void Hphl_igTableSetupColumn(const char* label, double width, int flags) {
    ImGui::TableSetupColumn(label, flags, (float)width);
}

__declspec(dllexport) void Hphl_igTableSetupScrollFreeze(int col, int row) {
    ImGui::TableSetupScrollFreeze(col, row);
}

// --- listagem e combo ----------------------------------------------------

// ImGui 1.92 tirou o overload ListBox(label, cur, count, height) em favor do
// array de const char*. Para o HP-HL (que passa uma string) mantemos a
// forma por quantidade e usamos o getter como trampolim, com a string
// partida por '|' mantida em um buffer estatico.
static char        g_ListBoxBuf[16][128];
static int         g_ListBoxCount = 0;

static const char* HphlListBoxGetter(void* user_data, int idx) {
    (void)user_data;
    if (idx < 0 || idx >= g_ListBoxCount) return "";
    return g_ListBoxBuf[idx];
}

__declspec(dllexport) int Hphl_igListBox(const char* label, int selected, int count, int height) {
    if (count > 16) count = 16;
    g_ListBoxCount = count;
    for (int i = 0; i < count; i++)
        snprintf(g_ListBoxBuf[i], sizeof(g_ListBoxBuf[i]), "Item %d", i);
    int cur = selected;
    ImGui::ListBox(label, &cur, HphlListBoxGetter, nullptr, count, height);
    return cur;
}

__declspec(dllexport) bool Hphl_igBeginCombo(const char* label, const char* preview, int flags) {
    return ImGui::BeginCombo(label, preview, flags);
}

__declspec(dllexport) void Hphl_igEndCombo() {
    ImGui::EndCombo();
}

// items separados por '|'; devolve o indice escolhido, ou -1.
// Quebra automatica em ';' e ',' para nao obrigar o HP-HL a gerenciar
// aspas dentro de um unico argumento de string.
__declspec(dllexport) int Hphl_igCombo(const char* label, int selected, const char* items, const char* preview) {
    if (!items) return selected;
    ImGui::PushID(label ? label : "##combo");
    static char buf[512];
    snprintf(buf, sizeof(buf), "%s", items);
    char* cur = buf;
    int idx = 0;
    int result = selected;
    while (true) {
        char* sep = strpbrk(cur, "|;,");
        if (sep) *sep = '\0';
        bool is_sel = (idx == selected);
        if (ImGui::Selectable(cur, is_sel)) result = idx;
        if (!sep) break;
        cur = sep + 1;
        idx++;
    }
    ImGui::PopID();
    (void)preview;
    return result;
}

// --- drag & drop: reparentar na Hierarchy, mover asset -------------------
// O payload e um int64 (o id do no/asset) e o tipo e uma string, para o
// alvo conseguir recusar payload de outro painel.

__declspec(dllexport) bool Hphl_igBeginDragDropSource(int flags) {
    return ImGui::BeginDragDropSource(flags);
}

__declspec(dllexport) bool Hphl_igSetDragDropPayload(const char* type, unsigned long long value) {
    return ImGui::SetDragDropPayload(type ? type : "hphl.item", &value, sizeof(value));
}

__declspec(dllexport) void Hphl_igEndDragDropSource() {
    ImGui::EndDragDropSource();
}

__declspec(dllexport) bool Hphl_igBeginDragDropTarget() {
    return ImGui::BeginDragDropTarget();
}

__declspec(dllexport) bool Hphl_igAcceptDragDropPayload(const char* type, unsigned int* out_value) {
    const ImGuiPayload* p = ImGui::AcceptDragDropPayload(type ? type : "hphl.item");
    if (!p || !p->Data) return false;
    if (out_value) *out_value = (unsigned int)(*(const unsigned long long*)p->Data);
    return true;
}

__declspec(dllexport) bool Hphl_igPeekDragDropPayload(const char* type, unsigned int* out_value) {
    const ImGuiPayload* p = ImGui::GetDragDropPayload();
    if (!p || !p->Data || !p->IsDataType(type ? type : "hphl.item")) return false;
    if (out_value) *out_value = (unsigned int)(*(const unsigned long long*)p->Data);
    return true;
}

__declspec(dllexport) void Hphl_igEndDragDropTarget() {
    ImGui::EndDragDropTarget();
}

// --- status e feedback ---------------------------------------------------

__declspec(dllexport) void Hphl_igProgressBar(double frac, double w, double h) {
    ImGui::ProgressBar((float)frac, ImVec2((float)w, (float)h));
}

__declspec(dllexport) bool Hphl_igIsItemHovered() {
    return ImGui::IsItemHovered();
}

__declspec(dllexport) bool Hphl_igIsItemActive() {
    return ImGui::IsItemActive();
}

__declspec(dllexport) void Hphl_igBeginTooltip() {
    ImGui::BeginTooltip();
}

__declspec(dllexport) void Hphl_igEndTooltip() {
    ImGui::EndTooltip();
}

// --- DrawList & Canvas ----------------------------------------------------

__declspec(dllexport) double Hphl_igGetCursorScreenPosX() {
    return (double)ImGui::GetCursorScreenPos().x;
}

__declspec(dllexport) double Hphl_igGetCursorScreenPosY() {
    return (double)ImGui::GetCursorScreenPos().y;
}

__declspec(dllexport) double Hphl_igGetMousePosX() {
    return (double)ImGui::GetIO().MousePos.x;
}

__declspec(dllexport) double Hphl_igGetMousePosY() {
    return (double)ImGui::GetIO().MousePos.y;
}

__declspec(dllexport) double Hphl_igGetMouseDeltaX() {
    return (double)ImGui::GetIO().MouseDelta.x;
}

__declspec(dllexport) double Hphl_igGetMouseDeltaY() {
    return (double)ImGui::GetIO().MouseDelta.y;
}

__declspec(dllexport) double Hphl_igGetMouseWheel() {
    return (double)ImGui::GetIO().MouseWheel;
}

__declspec(dllexport) bool Hphl_igIsMouseDown(int button) {
    return ImGui::IsMouseDown((ImGuiMouseButton)button);
}

__declspec(dllexport) bool Hphl_igInvisibleButton(const char* id, double w, double h) {
    return ImGui::InvisibleButton(id, ImVec2((float)w, (float)h), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
}

static inline ImU32 ToImCol(double r, double g, double b, double a) {
    int ir = (int)(r * 255.0); if (ir < 0) ir = 0; if (ir > 255) ir = 255;
    int ig = (int)(g * 255.0); if (ig < 0) ig = 0; if (ig > 255) ig = 255;
    int ib = (int)(b * 255.0); if (ib < 0) ib = 0; if (ib > 255) ib = 255;
    int ia = (int)(a * 255.0); if (ia < 0) ia = 0; if (ia > 255) ia = 255;
    return IM_COL32(ir, ig, ib, ia);
}

__declspec(dllexport) void Hphl_igDrawList_AddLine(double x1, double y1, double x2, double y2, double r, double g, double b, double a, double thickness) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddLine(ImVec2((float)x1, (float)y1), ImVec2((float)x2, (float)y2), ToImCol(r, g, b, a), (float)thickness);
}

__declspec(dllexport) void Hphl_igDrawList_AddRect(double x1, double y1, double x2, double y2, double r, double g, double b, double a, double rounding, double thickness) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddRect(ImVec2((float)x1, (float)y1), ImVec2((float)x2, (float)y2), ToImCol(r, g, b, a), (float)rounding, 0, (float)thickness);
}

__declspec(dllexport) void Hphl_igDrawList_AddRectFilled(double x1, double y1, double x2, double y2, double r, double g, double b, double a, double rounding) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddRectFilled(ImVec2((float)x1, (float)y1), ImVec2((float)x2, (float)y2), ToImCol(r, g, b, a), (float)rounding);
}

__declspec(dllexport) void Hphl_igDrawList_AddTriangleFilled(double x1, double y1, double x2, double y2, double x3, double y3, double r, double g, double b, double a) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddTriangleFilled(ImVec2((float)x1, (float)y1), ImVec2((float)x2, (float)y2), ImVec2((float)x3, (float)y3), ToImCol(r, g, b, a));
}

__declspec(dllexport) void Hphl_igDrawList_AddQuadFilled(double x1, double y1, double x2, double y2, double x3, double y3, double x4, double y4, double r, double g, double b, double a) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddQuadFilled(ImVec2((float)x1, (float)y1), ImVec2((float)x2, (float)y2), ImVec2((float)x3, (float)y3), ImVec2((float)x4, (float)y4), ToImCol(r, g, b, a));
}

__declspec(dllexport) void Hphl_igDrawList_AddCircleFilled(double cx, double cy, double radius, double r, double g, double b, double a, int segments) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddCircleFilled(ImVec2((float)cx, (float)cy), (float)radius, ToImCol(r, g, b, a), segments);
}

__declspec(dllexport) void Hphl_igDrawList_AddText(double x, double y, double r, double g, double b, double a, const char* text) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl && text) dl->AddText(ImVec2((float)x, (float)y), ToImCol(r, g, b, a), text);
}

__declspec(dllexport) void Hphl_igDrawList_AddTriangle(double x1, double y1, double x2, double y2, double x3, double y3, double r, double g, double b, double a, double thickness) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddTriangle(ImVec2((float)x1, (float)y1), ImVec2((float)x2, (float)y2), ImVec2((float)x3, (float)y3), ToImCol(r, g, b, a), (float)thickness);
}

__declspec(dllexport) void Hphl_igDrawList_AddQuad(double x1, double y1, double x2, double y2, double x3, double y3, double x4, double y4, double r, double g, double b, double a, double thickness) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddQuad(ImVec2((float)x1, (float)y1), ImVec2((float)x2, (float)y2), ImVec2((float)x3, (float)y3), ImVec2((float)x4, (float)y4), ToImCol(r, g, b, a), (float)thickness);
}

__declspec(dllexport) void Hphl_igDrawList_AddCircle(double cx, double cy, double radius, double r, double g, double b, double a, int segments, double thickness) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddCircle(ImVec2((float)cx, (float)cy), (float)radius, ToImCol(r, g, b, a), segments, (float)thickness);
}

// ==== ImGui::Image & Texture API ====

__declspec(dllexport) void Hphl_igImage(void* user_texture_id, double sizeX, double sizeY, double uv0_x, double uv0_y, double uv1_x, double uv1_y, double tint_r, double tint_g, double tint_b, double tint_a, double border_r, double border_g, double border_b, double border_a) {
    ImGui::Image((ImTextureID)user_texture_id, ImVec2((float)sizeX, (float)sizeY), ImVec2((float)uv0_x, (float)uv0_y), ImVec2((float)uv1_x, (float)uv1_y), ImVec4((float)tint_r, (float)tint_g, (float)tint_b, (float)tint_a), ImVec4((float)border_r, (float)border_g, (float)border_b, (float)border_a));
}

__declspec(dllexport) bool Hphl_igImageButton(const char* str_id, void* user_texture_id, double sizeX, double sizeY, double uv0_x, double uv0_y, double uv1_x, double uv1_y, double bg_r, double bg_g, double bg_b, double bg_a, double tint_r, double tint_g, double tint_b, double tint_a) {
    return ImGui::ImageButton(str_id, (ImTextureID)user_texture_id, ImVec2((float)sizeX, (float)sizeY), ImVec2((float)uv0_x, (float)uv0_y), ImVec2((float)uv1_x, (float)uv1_y), ImVec4((float)bg_r, (float)bg_g, (float)bg_b, (float)bg_a), ImVec4((float)tint_r, (float)tint_g, (float)tint_b, (float)tint_a));
}

__declspec(dllexport) void Hphl_igDrawList_AddImage(void* user_texture_id, double p_min_x, double p_min_y, double p_max_x, double p_max_y, double uv_min_x, double uv_min_y, double uv_max_x, double uv_max_y, double col_r, double col_g, double col_b, double col_a) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddImage((ImTextureID)user_texture_id, ImVec2((float)p_min_x, (float)p_min_y), ImVec2((float)p_max_x, (float)p_max_y), ImVec2((float)uv_min_x, (float)uv_min_y), ImVec2((float)uv_max_x, (float)uv_max_y), ToImCol(col_r, col_g, col_b, col_a));
}

__declspec(dllexport) void Hphl_igDrawList_AddImageQuad(void* user_texture_id, double p1_x, double p1_y, double p2_x, double p2_y, double p3_x, double p3_y, double p4_x, double p4_y, double uv1_x, double uv1_y, double uv2_x, double uv2_y, double uv3_x, double uv3_y, double uv4_x, double uv4_y, double col_r, double col_g, double col_b, double col_a) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddImageQuad((ImTextureID)user_texture_id, ImVec2((float)p1_x, (float)p1_y), ImVec2((float)p2_x, (float)p2_y), ImVec2((float)p3_x, (float)p3_y), ImVec2((float)p4_x, (float)p4_y), ImVec2((float)uv1_x, (float)uv1_y), ImVec2((float)uv2_x, (float)uv2_y), ImVec2((float)uv3_x, (float)uv3_y), ImVec2((float)uv4_x, (float)uv4_y), ToImCol(col_r, col_g, col_b, col_a));
}

__declspec(dllexport) void Hphl_igDrawList_AddImageRounded(void* user_texture_id, double p_min_x, double p_min_y, double p_max_x, double p_max_y, double uv_min_x, double uv_min_y, double uv_max_x, double uv_max_y, double col_r, double col_g, double col_b, double col_a, double rounding) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->AddImageRounded((ImTextureID)user_texture_id, ImVec2((float)p_min_x, (float)p_min_y), ImVec2((float)p_max_x, (float)p_max_y), ImVec2((float)uv_min_x, (float)uv_min_y), ImVec2((float)uv_max_x, (float)uv_max_y), ToImCol(col_r, col_g, col_b, col_a), (float)rounding);
}

// ==== Window & State Queries ====

__declspec(dllexport) bool Hphl_igIsWindowFocused(int flags) {
    return ImGui::IsWindowFocused(flags);
}

__declspec(dllexport) bool Hphl_igIsWindowHovered(int flags) {
    return ImGui::IsWindowHovered(flags);
}

__declspec(dllexport) double Hphl_igGetWindowPosX() {
    return (double)ImGui::GetWindowPos().x;
}

__declspec(dllexport) double Hphl_igGetWindowPosY() {
    return (double)ImGui::GetWindowPos().y;
}

__declspec(dllexport) void Hphl_igSetNextWindowFocus() {
    ImGui::SetNextWindowFocus();
}

__declspec(dllexport) void Hphl_igSetNextWindowBgAlpha(double alpha) {
    ImGui::SetNextWindowBgAlpha((float)alpha);
}

// ==== Item Queries ====

__declspec(dllexport) bool Hphl_igIsItemVisible() {
    return ImGui::IsItemVisible();
}

__declspec(dllexport) double Hphl_igGetItemRectMinX() {
    return (double)ImGui::GetItemRectMin().x;
}

__declspec(dllexport) double Hphl_igGetItemRectMinY() {
    return (double)ImGui::GetItemRectMin().y;
}

__declspec(dllexport) double Hphl_igGetItemRectMaxX() {
    return (double)ImGui::GetItemRectMax().x;
}

__declspec(dllexport) double Hphl_igGetItemRectMaxY() {
    return (double)ImGui::GetItemRectMax().y;
}

// ==== Input Queries ====

__declspec(dllexport) bool Hphl_igIsKeyReleased(int key) {
    if (key < ImGuiKey_NamedKey_BEGIN || key >= ImGuiKey_NamedKey_END) return false;
    return ImGui::IsKeyReleased((ImGuiKey)key);
}

__declspec(dllexport) bool Hphl_igIsMouseClicked(int button, bool repeat) {
    return ImGui::IsMouseClicked((ImGuiMouseButton)button, repeat);
}

__declspec(dllexport) bool Hphl_igIsMouseReleased(int button) {
    return ImGui::IsMouseReleased((ImGuiMouseButton)button);
}

// ==== Color Button ====

__declspec(dllexport) bool Hphl_igColorButton(const char* desc_id, double r, double g, double b, double a, int flags, double sizeX, double sizeY) {
    return ImGui::ColorButton(desc_id, ImVec4((float)r, (float)g, (float)b, (float)a), flags, ImVec2((float)sizeX, (float)sizeY));
}

// ==== Clipping Rectangles ====

__declspec(dllexport) void Hphl_igPushClipRect(double minX, double minY, double maxX, double maxY, bool intersectWithCurrentClipRect) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->PushClipRect(ImVec2((float)minX, (float)minY), ImVec2((float)maxX, (float)maxY), intersectWithCurrentClipRect);
}

__declspec(dllexport) void Hphl_igPopClipRect() {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) dl->PopClipRect();
}

// ============================================================================
// UX STUDIO WIDGETS & INPUT CAPTURE / CURSOR LOCK HELPERS
// ============================================================================

__declspec(dllexport) bool Hphl_igWantCaptureKeyboard() {
    return ImGui::GetCurrentContext() ? ImGui::GetIO().WantCaptureKeyboard : false;
}

__declspec(dllexport) bool Hphl_igWantCaptureMouse() {
    return ImGui::GetCurrentContext() ? ImGui::GetIO().WantCaptureMouse : false;
}

__declspec(dllexport) bool Hphl_igWantTextInput() {
    return ImGui::GetCurrentContext() ? ImGui::GetIO().WantTextInput : false;
}

__declspec(dllexport) bool Hphl_igIsAnyItemActive() {
    return ImGui::GetCurrentContext() ? ImGui::IsAnyItemActive() : false;
}

__declspec(dllexport) bool Hphl_igIsAnyItemFocused() {
    return ImGui::GetCurrentContext() ? ImGui::IsAnyItemFocused() : false;
}

__declspec(dllexport) void Hphl_igSetMouseDisabled(bool disabled) {
    if (!ImGui::GetCurrentContext()) return;
    ImGuiIO& io = ImGui::GetIO();
    if (disabled) {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        ImGui::SetMouseCursor(ImGuiMouseCursor_None);
    } else {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    }
}

__declspec(dllexport) void Hphl_igSetItemTooltip(const char* text) {
    if (text && text[0] && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(320.0f);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// --- Color Wheel Pickers (double* rgba = 4 doubles / 32 bytes; rgb = 3 doubles / 24 bytes) ---

__declspec(dllexport) bool Hphl_igColorEdit4Wheel(const char* label, double* rgba) {
    if (!rgba) return false;
    float c[4] = { (float)rgba[0], (float)rgba[1], (float)rgba[2], (float)rgba[3] };
    ImGuiColorEditFlags fl = ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_AlphaBar |
                             ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_DisplayRGB |
                             ImGuiColorEditFlags_DisplayHex;
    if (!ImGui::ColorEdit4(label, c, fl)) return false;
    rgba[0] = c[0]; rgba[1] = c[1]; rgba[2] = c[2]; rgba[3] = c[3];
    return true;
}

__declspec(dllexport) bool Hphl_igColorEdit3Wheel(const char* label, double* rgb) {
    if (!rgb) return false;
    float c[3] = { (float)rgb[0], (float)rgb[1], (float)rgb[2] };
    ImGuiColorEditFlags fl = ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_DisplayRGB |
                             ImGuiColorEditFlags_DisplayHex;
    if (!ImGui::ColorEdit3(label, c, fl)) return false;
    rgb[0] = c[0]; rgb[1] = c[1]; rgb[2] = c[2];
    return true;
}

__declspec(dllexport) bool Hphl_igColorPicker4Wheel(const char* label, double* rgba) {
    if (!rgba) return false;
    float c[4] = { (float)rgba[0], (float)rgba[1], (float)rgba[2], (float)rgba[3] };
    ImGuiColorEditFlags fl = ImGuiColorEditFlags_PickerHueWheel | ImGuiColorEditFlags_AlphaBar |
                             ImGuiColorEditFlags_AlphaPreviewHalf | ImGuiColorEditFlags_DisplayRGB |
                             ImGuiColorEditFlags_DisplayHex | ImGuiColorEditFlags_NoSidePreview;
    if (!ImGui::ColorPicker4(label, c, fl, nullptr)) return false;
    rgba[0] = c[0]; rgba[1] = c[1]; rgba[2] = c[2]; rgba[3] = c[3];
    return true;
}

// --- Modern Animated Pill Toggle Switch (retorna o novo valor bool, sem precisar de slot!) ---

__declspec(dllexport) bool Hphl_igToggleSwitch(const char* label, bool value) {
    bool v = value;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = ImGui::GetFrameHeight() * 0.78f;
    if (h < 18.0f) h = 18.0f;
    float w = h * 1.85f;
    float r = h * 0.5f;
    float padY = (ImGui::GetFrameHeight() - h) * 0.5f;
    ImVec2 trackMin(p.x, p.y + padY);
    ImVec2 trackMax(p.x + w, p.y + padY + h);

    // Separa texto visível da parte "##id"
    const char* idHash = label ? strstr(label, "##") : nullptr;
    size_t visLen = label ? (idHash ? (size_t)(idHash - label) : strlen(label)) : 0;
    ImVec2 txtSize = (visLen > 0) ? ImGui::CalcTextSize(label, label + visLen) : ImVec2(0, 0);
    float totalW = w + (visLen > 0 ? (8.0f + txtSize.x) : 0.0f);

    if (ImGui::InvisibleButton(label ? label : "##toggle", ImVec2(totalW, ImGui::GetFrameHeight()))) {
        v = !v;
    }
    bool hovered = ImGui::IsItemHovered();

    ImU32 bgCol;
    ImU32 borderCol;
    ImU32 knobCol;
    if (g_CurrentThemeId == 0) {
        if (v) {
            bgCol = hovered ? IM_COL32(47, 255, 17, 255) : IM_COL32(42, 202, 23, 255);
            borderCol = IM_COL32(95, 255, 70, 235);
            knobCol = IM_COL32(12, 12, 12, 255);
        } else {
            bgCol = hovered ? IM_COL32(58, 58, 58, 255) : IM_COL32(36, 36, 36, 255);
            borderCol = IM_COL32(84, 84, 84, 210);
            knobCol = IM_COL32(180, 180, 180, 255);
        }
    } else {
        if (v) {
            bgCol = hovered ? IM_COL32(62, 184, 245, 255) : IM_COL32(44, 158, 224, 255);
            borderCol = IM_COL32(110, 212, 255, 220);
        } else {
            bgCol = hovered ? IM_COL32(58, 64, 78, 255) : IM_COL32(40, 45, 56, 255);
            borderCol = IM_COL32(82, 90, 108, 200);
        }
        knobCol = IM_COL32(244, 247, 252, 255);
    }

    dl->AddRectFilled(trackMin, trackMax, bgCol, r);
    dl->AddRect(trackMin, trackMax, borderCol, r, 0, 1.0f);

    float knobX = v ? (trackMax.x - r) : (trackMin.x + r);
    float knobY = trackMin.y + r;
    dl->AddCircleFilled(ImVec2(knobX, knobY), r - 2.5f, knobCol, 16);

    if (visLen > 0) {
        ImU32 txtCol = v ? IM_COL32(244, 244, 244, 255) : IM_COL32(168, 168, 168, 255);
        float ty = p.y + (ImGui::GetFrameHeight() - txtSize.y) * 0.5f;
        dl->AddText(ImVec2(p.x + w + 8.0f, ty), txtCol, label, label + visLen);
    }
    return v;
}

// --- Modern Pill Toggle Button (com barra indicadora e tint de estado ativo) ---

__declspec(dllexport) bool Hphl_igToggleButton(const char* label, bool active, double w, double h, double ar, double ag, double ab) {
    bool mono = (g_CurrentThemeId == 0);
    ImVec4 base = active
        ? (mono ? ImVec4(0.18f, 0.18f, 0.18f, 1.0f) : ImVec4((float)(ar * 0.28 + 0.06), (float)(ag * 0.28 + 0.06), (float)(ab * 0.28 + 0.08), 1.0f))
        : (mono ? ImVec4(0.085f, 0.085f, 0.085f, 1.0f) : ImVec4(0.115f, 0.128f, 0.155f, 1.0f));
    ImVec4 hov = active
        ? (mono ? ImVec4(0.24f, 0.24f, 0.24f, 1.0f) : ImVec4((float)(ar * 0.36 + 0.08), (float)(ag * 0.36 + 0.08), (float)(ab * 0.36 + 0.10), 1.0f))
        : (mono ? ImVec4(0.145f, 0.145f, 0.145f, 1.0f) : ImVec4(0.170f, 0.190f, 0.232f, 1.0f));
    ImVec4 act = mono
        ? ImVec4(0.28f, 0.28f, 0.28f, 1.0f)
        : ImVec4((float)(ar * 0.48 + 0.08), (float)(ag * 0.48 + 0.08), (float)(ab * 0.48 + 0.10), 1.0f);
    ImVec4 bdr = active
        ? ImVec4((float)ar, (float)ag, (float)ab, 0.92f)
        : (mono ? ImVec4(0.22f, 0.22f, 0.22f, 0.78f) : ImVec4(0.22f, 0.25f, 0.31f, 0.70f));
    ImVec4 txt = active
        ? ImVec4(0.98f, 0.98f, 0.98f, 1.0f)
        : ImVec4(0.72f, 0.72f, 0.74f, 1.0f);

    ImGui::PushStyleColor(ImGuiCol_Button, base);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hov);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, act);
    ImGui::PushStyleColor(ImGuiCol_Border, bdr);
    ImGui::PushStyleColor(ImGuiCol_Text, txt);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, active ? 1.4f : 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f);
    bool clicked = ImGui::Button(label ? label : "##tb", ImVec2((float)w, (float)h));
    if (active) {
        ImVec2 rMin = ImGui::GetItemRectMin();
        ImVec2 rMax = ImGui::GetItemRectMax();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        if (dl) {
            dl->AddRectFilled(ImVec2(rMin.x + 4.0f, rMax.y - 2.5f), ImVec2(rMax.x - 4.0f, rMax.y - 0.5f),
                              ToImCol(ar, ag, ab, 1.0), 1.5f);
        }
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(5);
    return clicked;
}

// --- Accent CTA Button (Play, Stop, Save, Delete) ---

__declspec(dllexport) bool Hphl_igAccentButton(const char* label, double w, double h, double r, double g, double b) {
    double luma = 0.299 * r + 0.587 * g + 0.114 * b;
    bool lightBg = (luma > 0.62);
    ImVec4 base = lightBg
        ? ImVec4((float)(r * 0.94), (float)(g * 0.94), (float)(b * 0.94), 1.0f)
        : ImVec4((float)(r * 0.72), (float)(g * 0.72), (float)(b * 0.72), 1.0f);
    ImVec4 hov = lightBg
        ? ImVec4((float)(r > 1.0 ? 1.0 : r), (float)(g > 1.0 ? 1.0 : g), (float)(b > 1.0 ? 1.0 : b), 1.0f)
        : ImVec4((float)(r * 0.88), (float)(g * 0.88), (float)(b * 0.88), 1.0f);
    ImVec4 act = lightBg
        ? ImVec4((float)(r * 0.82), (float)(g * 0.82), (float)(b * 0.82), 1.0f)
        : ImVec4((float)r, (float)g, (float)b, 1.0f);
    ImVec4 bdr((float)(r * 1.05 > 1.0 ? 1.0 : r * 1.05), (float)(g * 1.05 > 1.0 ? 1.0 : g * 1.05), (float)(b * 1.05 > 1.0 ? 1.0 : b * 1.05), 0.95f);
    ImVec4 txt = lightBg ? ImVec4(0.05f, 0.05f, 0.05f, 1.0f) : ImVec4(0.98f, 0.99f, 1.0f, 1.0f);

    ImGui::PushStyleColor(ImGuiCol_Button, base);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hov);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, act);
    ImGui::PushStyleColor(ImGuiCol_Border, bdr);
    ImGui::PushStyleColor(ImGuiCol_Text, txt);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    bool clicked = ImGui::Button(label ? label : "##ab", ImVec2((float)w, (float)h));
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(5);
    return clicked;
}

// --- Segmented Controls (2 ou 3 opções conectadas estilo Studio) ---

__declspec(dllexport) int Hphl_igSegmented2(const char* id, int activeIdx, const char* l0, const char* l1) {
    int out = activeIdx;
    double ar = (g_CurrentThemeId == 0) ? 0.165 : 0.28;
    double ag = (g_CurrentThemeId == 0) ? 0.792 : 0.75;
    double ab = (g_CurrentThemeId == 0) ? 0.090 : 0.98;
    ImGui::PushID(id ? id : "##seg2");
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 4.0f));
    if (Hphl_igToggleButton(l0 ? l0 : "A", activeIdx == 0, 0.0, 0.0, ar, ag, ab)) out = 0;
    ImGui::SameLine();
    if (Hphl_igToggleButton(l1 ? l1 : "B", activeIdx == 1, 0.0, 0.0, ar, ag, ab)) out = 1;
    ImGui::PopStyleVar(1);
    ImGui::PopID();
    return out;
}

__declspec(dllexport) int Hphl_igSegmented3(const char* id, int activeIdx, const char* l0, const char* l1, const char* l2) {
    int out = activeIdx;
    double ar = (g_CurrentThemeId == 0) ? 0.165 : 0.28;
    double ag = (g_CurrentThemeId == 0) ? 0.792 : 0.75;
    double ab = (g_CurrentThemeId == 0) ? 0.090 : 0.98;
    ImGui::PushID(id ? id : "##seg3");
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f, 4.0f));
    if (Hphl_igToggleButton(l0 ? l0 : "A", activeIdx == 0, 0.0, 0.0, ar, ag, ab)) out = 0;
    ImGui::SameLine();
    if (Hphl_igToggleButton(l1 ? l1 : "B", activeIdx == 1, 0.0, 0.0, ar, ag, ab)) out = 1;
    ImGui::SameLine();
    if (Hphl_igToggleButton(l2 ? l2 : "C", activeIdx == 2, 0.0, 0.0, ar, ag, ab)) out = 2;
    ImGui::PopStyleVar(1);
    ImGui::PopID();
    return out;
}

// --- Color-Coded Axis Vector Drags (X=Vermelho, Y=Verde, Z=Azul com clique para reset!) ---

__declspec(dllexport) bool Hphl_igDragVec3Colored(const char* label, double* xyz, double resetVal, double speed) {
    if (!xyz) return false;
    bool changed = false;
    ImGui::PushID(label ? label : "##vec3");
    if (label && label[0] && label[0] != '#') {
        const char* h = strstr(label, "##");
        if (h) ImGui::TextUnformatted(label, h);
        else ImGui::TextUnformatted(label);
    }
    float avail = ImGui::GetContentRegionAvail().x;
    float btnW = 20.0f;
    float spacing = 4.0f;
    float dragW = (avail - btnW * 3.0f - spacing * 5.0f) / 3.0f;
    if (dragW < 36.0f) dragW = 36.0f;
    float lh = ImGui::GetFrameHeight();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, 4.0f));

    // X (Red)
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.18f, 0.20f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.26f, 0.28f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.92f, 0.30f, 0.32f, 1.0f));
    if (ImGui::Button("X##rx", ImVec2(btnW, lh))) { xyz[0] = resetVal; changed = true; }
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dragW);
    float fx = (float)xyz[0];
    if (ImGui::DragFloat("##x", &fx, (float)speed, 0.0f, 0.0f, "%.2f")) { xyz[0] = fx; changed = true; }

    // Y (Green)
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.56f, 0.24f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.72f, 0.32f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.30f, 0.82f, 0.38f, 1.0f));
    if (ImGui::Button("Y##ry", ImVec2(btnW, lh))) { xyz[1] = resetVal; changed = true; }
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dragW);
    float fy = (float)xyz[1];
    if (ImGui::DragFloat("##y", &fy, (float)speed, 0.0f, 0.0f, "%.2f")) { xyz[1] = fy; changed = true; }

    // Z (Blue)
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.38f, 0.72f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.50f, 0.88f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.32f, 0.58f, 0.96f, 1.0f));
    if (ImGui::Button("Z##rz", ImVec2(btnW, lh))) { xyz[2] = resetVal; changed = true; }
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dragW);
    float fz = (float)xyz[2];
    if (ImGui::DragFloat("##z", &fz, (float)speed, 0.0f, 0.0f, "%.2f")) { xyz[2] = fz; changed = true; }

    ImGui::PopStyleVar(1);
    ImGui::PopID();
    return changed;
}

__declspec(dllexport) bool Hphl_igDragVec2Colored(const char* label, double* xy, double resetVal, double speed, const char* tag0, const char* tag1) {
    if (!xy) return false;
    bool changed = false;
    ImGui::PushID(label ? label : "##vec2");
    if (label && label[0] && label[0] != '#') {
        const char* h = strstr(label, "##");
        if (h) ImGui::TextUnformatted(label, h);
        else ImGui::TextUnformatted(label);
    }
    float avail = ImGui::GetContentRegionAvail().x;
    float btnW = 22.0f;
    float spacing = 4.0f;
    float dragW = (avail - btnW * 2.0f - spacing * 3.0f) * 0.5f;
    if (dragW < 42.0f) dragW = 42.0f;
    float lh = ImGui::GetFrameHeight();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, 4.0f));

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.68f, 0.18f, 0.20f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.26f, 0.28f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.92f, 0.30f, 0.32f, 1.0f));
    if (ImGui::Button(tag0 ? tag0 : "X", ImVec2(btnW, lh))) { xy[0] = resetVal; changed = true; }
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dragW);
    float fx = (float)xy[0];
    if (ImGui::DragFloat("##v0", &fx, (float)speed, 0.0f, 0.0f, "%.1f")) { xy[0] = fx; changed = true; }

    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.56f, 0.24f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.24f, 0.72f, 0.32f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.30f, 0.82f, 0.38f, 1.0f));
    if (ImGui::Button(tag1 ? tag1 : "Y", ImVec2(btnW, lh))) { xy[1] = resetVal; changed = true; }
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dragW);
    float fy = (float)xy[1];
    if (ImGui::DragFloat("##v1", &fy, (float)speed, 0.0f, 0.0f, "%.1f")) { xy[1] = fy; changed = true; }

    ImGui::PopStyleVar(1);
    ImGui::PopID();
    return changed;
}

// --- Section Header, Status Badge, Search Box & Scaled DrawList Text ---

__declspec(dllexport) void Hphl_igSectionHeader(const char* title, double r, double g, double b) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    if (w < 60.0f) w = 60.0f;
    float h = 24.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) {
        ImU32 barBg = (g_CurrentThemeId == 0) ? IM_COL32(22, 22, 22, 235) : IM_COL32(28, 32, 42, 220);
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), barBg, 4.0f);
        dl->AddRectFilled(p, ImVec2(p.x + 3.5f, p.y + h), ToImCol(r, g, b, 1.0), 2.0f);
        if (title) {
            dl->AddText(ImVec2(p.x + 10.0f, p.y + 4.0f), ToImCol(r * 0.45 + 0.55, g * 0.45 + 0.55, b * 0.45 + 0.55, 1.0), title);
        }
    }
    ImGui::Dummy(ImVec2(w, h + 2.0f));
}

__declspec(dllexport) void Hphl_igBadge(const char* text, double r, double g, double b) {
    if (!text) return;
    ImVec2 ts = ImGui::CalcTextSize(text);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float pw = ts.x + 14.0f;
    float ph = ts.y + 6.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (dl) {
        dl->AddRectFilled(p, ImVec2(p.x + pw, p.y + ph), ToImCol(r * 0.26, g * 0.26, b * 0.26, 0.92), ph * 0.5f);
        dl->AddRect(p, ImVec2(p.x + pw, p.y + ph), ToImCol(r, g, b, 0.85), ph * 0.5f, 0, 1.0f);
        dl->AddText(ImVec2(p.x + 7.0f, p.y + 3.0f), ToImCol(r * 0.3 + 0.7, g * 0.3 + 0.7, b * 0.3 + 0.7, 1.0), text);
    }
    ImGui::Dummy(ImVec2(pw, ph));
}

__declspec(dllexport) bool Hphl_igSearchBox(const char* id, const char* hint, int buf_id, double width) {
    if (buf_id < 0 || buf_id >= 128) return false;
    bool changed = false;
    bool hasText = g_InputTextBuffers[buf_id][0] != '\0';
    float clearW = hasText ? 24.0f : 0.0f;
    float w = (width > 10.0) ? (float)width : ImGui::GetContentRegionAvail().x;
    float inputW = w - (hasText ? (clearW + 4.0f) : 0.0f);
    if (inputW < 40.0f) inputW = 40.0f;

    ImGui::PushID(id ? id : "##search");
    ImGui::SetNextItemWidth(inputW);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f);
    if (ImGui::InputTextWithHint("##in", hint ? hint : "Search...", g_InputTextBuffers[buf_id], sizeof(g_InputTextBuffers[buf_id]))) {
        changed = true;
    }
    ImGui::PopStyleVar(1);
    if (hasText) {
        ImGui::SameLine(0.0f, 4.0f);
        if (ImGui::Button("X##clr", ImVec2(clearW, 0.0f))) {
            g_InputTextBuffers[buf_id][0] = '\0';
            changed = true;
        }
    }
    ImGui::PopID();
    return changed;
}

__declspec(dllexport) void Hphl_igDrawList_AddTextScaled(double x, double y, double fontSizePx, double r, double g, double b, double a, const char* text) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!dl || !text) return;
    ImFont* font = ImGui::GetFont();
    float fsz = (float)fontSizePx;
    if (fsz < 6.0f) fsz = 6.0f;
    if (fsz > 96.0f) fsz = 96.0f;
    dl->AddText(font, fsz, ImVec2((float)x, (float)y), ToImCol(r, g, b, a), text);
}

__declspec(dllexport) double Hphl_igCalcTextSizeScaledX(const char* text, double fontSizePx) {
    if (!text || !text[0]) return 0.0;
    ImFont* font = ImGui::GetFont();
    float fsz = (float)fontSizePx;
    if (fsz < 6.0f) fsz = 6.0f;
    if (fsz > 96.0f) fsz = 96.0f;
    if (font) {
        return (double)font->CalcTextSizeA(fsz, FLT_MAX, 0.0f, text).x;
    }
    return (double)ImGui::CalcTextSize(text).x * (fsz / 16.0);
}

#ifdef __cplusplus
}
#endif
