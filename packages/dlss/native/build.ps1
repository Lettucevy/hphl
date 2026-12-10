# build.ps1 - Compila a ponte dlss.dll (NGX/DLSS Super Resolution, Vulkan).
#
# Por que MSVC (e nao o g++ ucrt64 do pacote imgui): o nvsdk_ngx_s.lib e um
# archive MSVC (/MT) que puxa o CRT, a STL e o strsafe da Microsoft. O gcc do
# MinGW nao fecha esses simbolos (__security_cookie, vetores da STL, strsafe);
# com o cl.exe o link e o caminho suportado pela NVIDIA e fecha limpo.
# A fronteira continua sendo a DLL: o HPHL linka via -ldlss (import lib
# dlss.lib copiada para libdlss.a), com a dlss.dll ao lado do executavel.
$ErrorActionPreference = "Stop"

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $ScriptDir

$Vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (!(Test-Path $Vswhere)) {
  Write-Host "==> vswhere.exe nao encontrado - MSVC indisponivel." -ForegroundColor Red
  Pop-Location
  exit 1
}

$VsPath = & $Vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $VsPath) {
  Write-Host "==> Visual Studio com C++ x64 nao encontrado." -ForegroundColor Red
  Pop-Location
  exit 1
}

$Vcvars = Join-Path $VsPath "VC\Auxiliary\Build\vcvars64.bat"
if (!(Test-Path $Vcvars)) {
  Write-Host "==> vcvars64.bat nao encontrado em $Vcvars" -ForegroundColor Red
  Pop-Location
  exit 1
}

$VulkanSdk = $env:VULKAN_SDK
if (-not $VulkanSdk) {
  $VulkanSdk = "C:\VulkanSDK\1.4.313.1"
}
if (!(Test-Path (Join-Path $VulkanSdk "Include\vulkan\vulkan.h"))) {
  Write-Host "==> SDK Vulkan nao encontrado em $VulkanSdk (defina VULKAN_SDK)." -ForegroundColor Red
  Pop-Location
  exit 1
}

Write-Host "==> Compilando dlss.dll (ponte NGX/DLSS Vulkan, MSVC)..." -ForegroundColor Cyan

$ClArgs = @(
  "/nologo",
  "/std:c++17",
  "/O2",
  "/MT",
  "/EHsc",
  "/W3",
  "/LD",
  "/DNOMINMAX",
  "/DWIN32_LEAN_AND_MEAN",
  "/I.",
  "/Isdk\include",
  ('/I"' + $VulkanSdk + '\Include"'),
  "hphl_dlss.cpp",
  "sdk\lib\nvsdk_ngx_s.lib",
  ('"' + $VulkanSdk + '\Lib\vulkan-1.lib"'),
  "user32.lib",
  "advapi32.lib",
  "ole32.lib",
  "/link",
  "/IMPLIB:..\dlss.lib",
  "/OUT:..\dlss.dll"
)

$CmdLine = '"' + $Vcvars + '" >nul 2>&1 && cl ' + ($ClArgs -join " ")
cmd.exe /c $CmdLine

if ($LASTEXITCODE -ne 0) {
  Write-Host "==> Falha na compilacao da dlss.dll." -ForegroundColor Red
  Pop-Location
  exit 1
}

# O ld do MinGW procura -ldlss em libdlss.a; a import lib MSVC (dlss.lib) e um
# archive COFF valido e funciona com esse nome. Mantemos as duas copias.
Copy-Item -Force "..\dlss.lib" "..\libdlss.a"

# Limpa os .obj deixados na pasta nativa.
Remove-Item -Force "*.obj" -ErrorAction SilentlyContinue

# O /IMPLIB deixa um .exp residual do lado das libs; nao faz parte do pacote.
Remove-Item -Force "..\dlss.exp" -ErrorAction SilentlyContinue

Write-Host "==> dlss.dll + libdlss.a geradas com sucesso em packages/dlss/!" -ForegroundColor Green
Pop-Location
