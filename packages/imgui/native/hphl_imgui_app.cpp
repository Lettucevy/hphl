#include <windows.h>
#include <d3d11.h>
#include "cimgui/imgui/imgui.h"
#include "cimgui/imgui/backends/imgui_impl_win32.h"
#include "cimgui/imgui/backends/imgui_impl_dx11.h"

static ID3D11Device*            g_pd3dDevice = NULL;
static ID3D11DeviceContext*     g_pd3dDeviceContext = NULL;
static IDXGISwapChain*          g_pSwapChain = NULL;
static ID3D11RenderTargetView*  g_mainRenderTargetView = NULL;
static HWND                     g_hWnd = NULL;
static WNDPROC                  g_pOriginalWndProc = NULL;
static bool                     g_bShouldClose = false;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

extern "C" __declspec(dllexport) void Hphl_ImGui_Resize(int width, int height);

static LRESULT CALLBACK SubclassWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg) {
    case WM_SIZE:
        if (g_pd3dDevice != NULL && wParam != SIZE_MINIMIZED) {
            Hphl_ImGui_Resize((int)LOWORD(lParam), (int)HIWORD(lParam));
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) // Disable ALT application menu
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

#ifdef __cplusplus
extern "C" {
#endif

__declspec(dllexport) int Hphl_ImGui_WndProcHandler(void* hwnd, unsigned int msg, unsigned __int64 wp, __int64 lp) {
    return (int)ImGui_ImplWin32_WndProcHandler((HWND)hwnd, (UINT)msg, (WPARAM)wp, (LPARAM)lp);
}

__declspec(dllexport) bool Hphl_ImGui_ShouldClose() {
    return g_bShouldClose;
}

__declspec(dllexport) void Hphl_ImGui_SetShouldClose(bool close) {
    g_bShouldClose = close;
}

__declspec(dllexport) bool Hphl_ImGui_Init(void* hwnd) {
    g_hWnd = (HWND)hwnd;
    if (!g_hWnd) return false;
    g_bShouldClose = false;

    // Setup swap chain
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

    // Create render target
    ID3D11Texture2D* pBackBuffer = NULL;
    if (g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer)) == S_OK) {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, NULL, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }

    // Setup Dear ImGui context
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

    // Load Consolas font for crisp editor and UI text
    ImFontConfig font_cfg;
    font_cfg.OversampleH = 2;
    font_cfg.OversampleV = 2;
    if (GetFileAttributesA("C:\\Windows\\Fonts\\consola.ttf") != INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 16.0f, &font_cfg);
    } else if (GetFileAttributesA("C:\\Windows\\Fonts\\segoeui.ttf") != INVALID_FILE_ATTRIBUTES) {
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.0f, &font_cfg);
    } else {
        io.Fonts->AddFontDefault();
    }

    // Dark style with modern accents
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 4.0f;
    style.FrameRounding = 3.0f;
    style.PopupRounding = 3.0f;
    style.ScrollbarRounding = 4.0f;
    style.GrabRounding = 3.0f;
    style.TabRounding = 3.0f;
    style.ItemSpacing = ImVec2(8.0f, 6.0f);
    style.FramePadding = ImVec2(6.0f, 4.0f);

    // Init backends
    ImGui_ImplWin32_Init(g_hWnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    // Subclass WndProc to receive all Win32 messages natively
    g_pOriginalWndProc = (WNDPROC)SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)SubclassWndProc);

    return true;
}

__declspec(dllexport) void Hphl_ImGui_Resize(int width, int height) {
    if (g_pSwapChain && width > 0 && height > 0) {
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

__declspec(dllexport) void Hphl_ImGui_NewFrame() {
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
}

__declspec(dllexport) void Hphl_ImGui_Render(double r, double g, double b, double a) {
    ImGui::Render();
    const float clear_color[4] = { (float)r, (float)g, (float)b, (float)a };
    if (g_pd3dDeviceContext && g_mainRenderTargetView) {
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, NULL);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_color);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }
}

__declspec(dllexport) void Hphl_ImGui_Present(int vsync) {
    if (g_pSwapChain) {
        g_pSwapChain->Present(vsync ? 1 : 0, 0);
    }
}

__declspec(dllexport) void Hphl_ImGui_Shutdown() {
    if (g_hWnd && g_pOriginalWndProc) {
        SetWindowLongPtrA(g_hWnd, GWLP_WNDPROC, (LONG_PTR)g_pOriginalWndProc);
        g_pOriginalWndProc = NULL;
    }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    if (g_mainRenderTargetView) { g_mainRenderTargetView->Release(); g_mainRenderTargetView = NULL; }
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = NULL; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = NULL; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = NULL; }
}

// ==== HP-HL ImGui API Wrappers (double ABI for HP-HL compatibility) ====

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


#ifdef __cplusplus
}
#endif
