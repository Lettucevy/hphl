# build_ide.ps1 - Compila o HP-HL Studio IDE (100% Nativo em HP-HL)
param(
  [string]$Backend = "llvm",
  [int]$Opt = 2
)

$Hphlc = "C:\Projetos\HPHL\compiler\bin\hphlc.exe"
$Root = "C:\Projetos\HPHL"
$PkgDir = "C:\Projetos\HPHL\packages"

Write-Host "==> Compilando HP-HL Studio IDE v2 (100% HP-HL)..." -ForegroundColor Cyan
$compileArgs = @(
  "--backend", $Backend,
  "-O$Opt",
  "-I", $PkgDir,
  "-I", $Root,
  "$Root\ide\Main.hphl",
  "-o", "$Root\ide\HPHLStudio.exe"
)
& $Hphlc @compileArgs

if ($LASTEXITCODE -eq 0) {
  Write-Host "==> HPHLStudio.exe gerado com sucesso!" -ForegroundColor Green
} else {
  Write-Host "==> Falha na compilação do HP-HL Studio IDE." -ForegroundColor Red
}
