# build.ps1 - Compila meshopt.dll e libmeshopt.a com GCC ucrt64
$ErrorActionPreference = "Stop"

$Gxx = "C:\msys64\ucrt64\bin\g++.exe"
if (!(Test-Path $Gxx)) {
  $Gxx = "g++.exe"
}

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $ScriptDir

Write-Host "==> Compilando meshopt.dll (meshoptimizer + Cluster LOD + FFI)..." -ForegroundColor Cyan

$Sources = @(
  "src/allocator.cpp",
  "src/clusterizer.cpp",
  "src/indexanalyzer.cpp",
  "src/indexcodec.cpp",
  "src/indexgenerator.cpp",
  "src/meshletcodec.cpp",
  "src/meshletutils.cpp",
  "src/opacitymap.cpp",
  "src/overdrawoptimizer.cpp",
  "src/partition.cpp",
  "src/quantization.cpp",
  "src/rasterizer.cpp",
  "src/remesher.cpp",
  "src/simplifier.cpp",
  "src/spatialorder.cpp",
  "src/stripifier.cpp",
  "src/tangentspace.cpp",
  "src/vcacheoptimizer.cpp",
  "src/vertexcodec.cpp",
  "src/vertexfilter.cpp",
  "src/vfetchoptimizer.cpp",
  "src/meshopt_clusterlod.cpp",
  "hphl_meshopt.cpp"
)

$OutDll = "..\meshopt.dll"
$OutLib = "..\libmeshopt.a"

$Args = @(
  "-shared",
  "-O3",
  "-s",
  "-std=c++17",
  "-DNDEBUG",
  "-I.",
  "-Isrc"
) + $Sources + @(
  "-static-libgcc",
  "-static-libstdc++",
  "-o", $OutDll,
  "-Wl,--out-implib,$OutLib"
)

& $Gxx @Args

if ($LASTEXITCODE -eq 0) {
  Write-Host "==> meshopt.dll + libmeshopt.a geradas com sucesso!" -ForegroundColor Green

  # Copia para os locais necessarios
  Copy-Item -Force $OutDll "..\..\..\compiler\bin\meshopt.dll" -ErrorAction SilentlyContinue
  Copy-Item -Force $OutDll "C:\Projetos\ProkionEngine\meshopt.dll" -ErrorAction SilentlyContinue
  Copy-Item -Force $OutLib "..\meshopt.lib" -ErrorAction SilentlyContinue

  Write-Host "==> meshopt.dll copiada para ProkionEngine e compiler/bin." -ForegroundColor Green
} else {
  Write-Host "==> Falha na compilação do meshopt.dll." -ForegroundColor Red
  Pop-Location
  exit 1
}

Pop-Location
