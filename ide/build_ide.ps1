# build_ide.ps1 - Compila a HP-HL IDE (100% Nativo em HP-HL)
param(
  [string]$Backend = "llvm",
  [int]$Opt = 2
)

$Hphlc = "C:\Projetos\HPHL\compiler\bin\hphlc.exe"
$Root = "C:\Projetos\HPHL"
$PkgDir = "C:\Projetos\HPHL\packages"

$env:HPHL_LIBDIR = "$PkgDir\imgui"
Write-Host "==> Compilando HP-HL IDE v3 (Dear ImGui + DirectX 11 + HP-HL)..." -ForegroundColor Cyan
$compileArgs = @(
  "--backend", $Backend,
  "-O$Opt",
  "-I", $PkgDir,
  "-I", $Root,
  "$Root\ide\Main.hphl",
  "-o", "$Root\ide\HPHL_IDE.exe"
)
& $Hphlc @compileArgs

if ($LASTEXITCODE -eq 0) {
  Write-Host "==> HPHL_IDE.exe gerado com sucesso!" -ForegroundColor Green
} else {
  Write-Host "==> Falha na compilação da HP-HL IDE." -ForegroundColor Red
}
