# build.ps1 - Compila a ponte nrd.dll (NRD ReBLUR via NRDIntegration/NRI).
#
# Duas etapas, na ordem:
#   1. cmake configura/compila o NRD (biblioteca estatica, shaders SPIR-V
#      embutidos) + NRI (estatico) a partir do fonte vendorizado em native/NRD.
#      O proprio CMake baixa as deps (ShaderMake, MathLib, NRI, DXC) via
#      FetchContent - a primeira execucao PRECISA de rede.
#   2. cl.exe (MSVC) compila hphl_nrd.cpp e linka NRD.lib + NRI*.lib +
#      ShaderMakeBlob.lib + vulkan-1.lib numa unica nrd.dll (/MT, mesmo
#      racional do pacote dlss: sem dependencia de CRT dinamico).
#
# Saida na raiz do pacote: nrd.dll, nrd.lib (import lib) e libnrd.a (copia
# pro -lnrd do MinGW/HPHL).
$ErrorActionPreference = "Stop"

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $ScriptDir

$NrdSrc = Join-Path $ScriptDir "NRD"
$NrdBuild = Join-Path $ScriptDir "_build"

if (!(Test-Path (Join-Path $NrdSrc "CMakeLists.txt"))) {
  Write-Host "==> Fonte do NRD nao encontrado em $NrdSrc" -ForegroundColor Red
  Pop-Location
  exit 1
}

# --- MSVC -------------------------------------------------------------------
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

$Cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $Cmake) {
  Write-Host "==> cmake nao encontrado no PATH." -ForegroundColor Red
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

# --- 1. NRD + NRI estaticos (/MT, so SPIR-V) --------------------------------
Write-Host "==> Configurando NRD + NRI (vs CMake, deps via FetchContent)..." -ForegroundColor Cyan
& $Cmake -S $NrdSrc -B $NrdBuild -G "Visual Studio 18 2026" -A x64 `
  -DNRD_STATIC_LIBRARY=ON `
  -DNRD_NRI=ON `
  -DNRI_STATIC_LIBRARY=ON `
  -DNRD_EMBEDS_SPIRV_SHADERS=ON `
  -DNRD_EMBEDS_DXIL_SHADERS=OFF `
  -DNRD_EMBEDS_DXBC_SHADERS=OFF `
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
if ($LASTEXITCODE -ne 0) {
  Write-Host "==> Falha no configure do NRD." -ForegroundColor Red
  Pop-Location
  exit 1
}

Write-Host "==> Compilando NRD + NRI (Release)..." -ForegroundColor Cyan
& $Cmake --build $NrdBuild --config Release -j
if ($LASTEXITCODE -ne 0) {
  Write-Host "==> Falha no build do NRD." -ForegroundColor Red
  Pop-Location
  exit 1
}

function Find-ReleaseLib([string]$Name) {
  $roots = @($NrdBuild, (Join-Path $NrdSrc "_Bin"))
  foreach ($root in $roots) {
    $hit = Get-ChildItem $root -Recurse -Filter $Name -ErrorAction SilentlyContinue |
      Where-Object { $_.FullName -match '\\Release\\' } |
      Select-Object -First 1
    if ($hit) { return $hit.FullName }
  }
  throw "lib $Name nao encontrada (Release) em $NrdBuild nem em $NrdSrc\_Bin"
}

$NrdLib = Find-ReleaseLib "NRD.lib"
$NriLib = Find-ReleaseLib "NRI.lib"
$NriSharedLib = Find-ReleaseLib "NRI_Shared.lib"
$NriVkLib = Find-ReleaseLib "NRI_VK.lib"
$NriValLib = Find-ReleaseLib "NRI_Validation.lib"
$BlobLib = Find-ReleaseLib "ShaderMakeBlob.lib"
$NriInc = Get-ChildItem $NrdBuild -Recurse -Directory -Filter "Include" -ErrorAction SilentlyContinue |
  Where-Object { $_.FullName -match 'nri-src' } | Select-Object -First 1
if (-not $NriInc) { throw "headers do NRI nao encontrados em $NrdBuild" }
$NriInc = $NriInc.FullName

# --- 2. nrd.dll (ponte C) ---------------------------------------------------
Write-Host "==> Compilando nrd.dll (ponte NRD ReBLUR, MSVC)..." -ForegroundColor Cyan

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
  "/D_CRT_SECURE_NO_WARNINGS",
  "/I.",
  ('/I"' + (Join-Path $NrdSrc "Include") + '"'),
  ('/I"' + (Join-Path $NrdSrc "Integration") + '"'),
  ('/I"' + $NriInc + '"'),
  "hphl_nrd.cpp",
  ('"' + $NrdLib + '"'),
  ('"' + $BlobLib + '"'),
  ('"' + $NriLib + '"'),
  ('"' + $NriSharedLib + '"'),
  ('"' + $NriVkLib + '"'),
  ('"' + $NriValLib + '"'),
  ('"' + $VulkanSdk + '\Lib\vulkan-1.lib"'),
  "user32.lib",
  "advapi32.lib",
  "ole32.lib",
  "/link",
  "/IMPLIB:..\nrd.lib",
  "/OUT:..\nrd.dll"
)

$CmdLine = '"' + $Vcvars + '" >nul 2>&1 && cl ' + ($ClArgs -join " ")
cmd.exe /c $CmdLine

if ($LASTEXITCODE -ne 0) {
  Write-Host "==> Falha na compilacao da nrd.dll." -ForegroundColor Red
  Pop-Location
  exit 1
}

# O ld do MinGW procura -lnrd em libnrd.a; a import lib MSVC (nrd.lib) e um
# archive COFF valido e funciona com esse nome. Mantemos as duas copias.
Copy-Item -Force "..\nrd.lib" "..\libnrd.a"

# Limpa os .obj deixados na pasta nativa e o .exp residual do /IMPLIB.
Remove-Item -Force "*.obj" -ErrorAction SilentlyContinue
Remove-Item -Force "..\nrd.exp" -ErrorAction SilentlyContinue

Write-Host "==> nrd.dll + libnrd.a geradas com sucesso em packages/nrd/!" -ForegroundColor Green
Pop-Location

# Exit code explicito: no PS 5.1 o -File devolve 1 quando um comando nativo
# escreve em stderr (o CMake do NRD imprime "NRD: v4.18.0" em stderr, o que
# vira NativeCommandError) - com o build OK isso nao pode reprovar o script.
exit 0
