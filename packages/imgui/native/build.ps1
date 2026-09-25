# build.ps1 - Compila cimgui.dll com DirectX 11, Win32 e ImGuiColorTextEdit
$ErrorActionPreference = "Stop"

$Gxx = "C:\msys64\ucrt64\bin\g++.exe"
if (!(Test-Path $Gxx)) {
  $Gxx = "g++.exe"
}

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $ScriptDir

Write-Host "==> Compilando cimgui.dll (Dear ImGui + DX11 + Win32 + TextEditor)..." -ForegroundColor Cyan

$Sources = @(
  "cimgui/cimgui.cpp",
  "cimgui/imgui/imgui.cpp",
  "cimgui/imgui/imgui_demo.cpp",
  "cimgui/imgui/imgui_draw.cpp",
  "cimgui/imgui/imgui_tables.cpp",
  "cimgui/imgui/imgui_widgets.cpp",
  "cimgui/imgui/backends/imgui_impl_win32.cpp",
  "cimgui/imgui/backends/imgui_impl_dx11.cpp",
  "textedit/TextEditor.cpp",
  "cimgui_textedit.cpp",
  "hphl_imgui_app.cpp"
)

$Includes = @(
  "-I.",
  "-Icimgui",
  "-Icimgui/imgui",
  "-Itextedit"
)

$Defines = @(
  "-DIMGUI_API=__declspec(dllexport)",
  "-DIMGUI_IMPL_API=__declspec(dllexport)",
  "-DCIMGUI_API=__declspec(dllexport)",
  "-D_WIN32_WINNT=0x0601"
)

$Libs = @(
  "-ld3d11",
  "-ld3dcompiler",
  "-ldxgi",
  "-lgdi32",
  "-ldwmapi",
  "-luxtheme",
  "-static-libgcc",
  "-static-libstdc++"
)

$OutDll = "..\cimgui.dll"
$OutLib = "..\libcimgui.a"

$Args = @(
  "-shared",
  "-O3",
  "-s",
  "-std=c++17"
) + $Includes + $Defines + $Sources + $Libs + @("-o", $OutDll, "-Wl,--out-implib,$OutLib")

& $Gxx @Args

if ($LASTEXITCODE -eq 0) {
  Write-Host "==> cimgui.dll gerada com sucesso em packages/imgui/cimgui.dll!" -ForegroundColor Green
  
  Copy-Item -Force $OutDll "..\..\..\ide\cimgui.dll"
  Write-Host "==> cimgui.dll copiada para ide/cimgui.dll." -ForegroundColor Green
} else {
  Write-Host "==> Falha na compilação da cimgui.dll." -ForegroundColor Red
  Pop-Location
  exit 1
}

Pop-Location
