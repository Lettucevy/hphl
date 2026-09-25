# build.ps1 - Compila hphl_skia.dll para o pacote skia do HP-HL
$ErrorActionPreference = "Stop"

$Gxx = "C:\msys64\ucrt64\bin\g++.exe"
if (!(Test-Path $Gxx)) {
  $Gxx = "g++.exe"
}

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $ScriptDir

Write-Host "==> Compilando hphl_skia.dll (Google Skia 2D Vector Engine)..." -ForegroundColor Cyan

$OutDll = "..\hphl_skia.dll"
$OutLib = "..\libhphl_skia.a"

$Args = @(
  "-shared",
  "-O3",
  "-s",
  "-std=c++17",
  "hphl_skia.cpp",
  "-lgdi32",
  "-luser32",
  "-static-libgcc",
  "-static-libstdc++",
  "-o", $OutDll,
  "-Wl,--out-implib,$OutLib"
)

& $Gxx @Args

if ($LASTEXITCODE -eq 0) {
  Write-Host "==> hphl_skia.dll gerada com sucesso em packages/skia/hphl_skia.dll!" -ForegroundColor Green
  Copy-Item -Force $OutDll "..\..\..\hphl_skia.dll"
  Copy-Item -Force "..\libSkiaSharp.dll" "..\..\..\libSkiaSharp.dll"
} else {
  Write-Host "==> Falha na compilação de hphl_skia.dll." -ForegroundColor Red
  Pop-Location
  exit 1
}

Pop-Location
