# build_ide.ps1 - Compila a HP-HL IDE (100% Nativo em HP-HL)
param(
  [string]$Backend = "llvm",
  [int]$Opt = 2
)

$Hphlc = "C:\Projetos\HPHL\compiler\bin\hphlc.exe"
$Root = "C:\Projetos\HPHL"
$PkgDir = "C:\Projetos\HPHL\packages"

$env:HPHL_LIBDIR = "$PkgDir\imgui"
Write-Host "==> Compilando HP-HL IDE v1 (Dear ImGui + DirectX 11 + HP-HL)..." -ForegroundColor Cyan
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
  exit 1
}

# Ícones .ico derivam dos .png (fonte da verdade em assets/).
# Regenera quando o PNG está mais novo que o ICO correspondente.
$PngToIco = @(
  @("$Root\assets\Hphl-IDE.png", "$Root\assets\Hphl-IDE.ico"),
  @("$Root\assets\HphlFile.png", "$Root\assets\HphlFile.ico")
)
foreach ($Pair in $PngToIco) {
  if ((Test-Path $Pair[0]) -and (!(Test-Path $Pair[1]) -or ((Get-Item $Pair[0]).LastWriteTime -gt (Get-Item $Pair[1]).LastWriteTime))) {
    Write-Host "==> Regenerando $($Pair[1]) a partir do PNG..." -ForegroundColor Cyan
    & python "$Root\tools\png2ico.py" $Pair[0] $Pair[1]
  }
}

# Ícone do executável (assets/Hphl-IDE.ico) via addicon (UpdateResource).
# Gera ide/addicon.exe a partir de ide/addicon.c quando necessário.
$AddIconSrc = "$Root\ide\addicon.c"
$AddIconExe = "$Root\ide\addicon.exe"
$IdeIco = "$Root\assets\Hphl-IDE.ico"
$NeedAddIcon = $true
if ((Test-Path $AddIconExe) -and (Test-Path $AddIconSrc)) {
  if ((Get-Item $AddIconExe).LastWriteTime -ge (Get-Item $AddIconSrc).LastWriteTime) {
    $NeedAddIcon = $false
  }
}
if ($NeedAddIcon) {
  $Gcc = "C:\msys64\ucrt64\bin\gcc.exe"
  if (!(Test-Path $Gcc)) { $Gcc = "gcc.exe" }
  Write-Host "==> Compilando addicon.exe..." -ForegroundColor Cyan
  & $Gcc -O2 -o $AddIconExe $AddIconSrc
  if ($LASTEXITCODE -ne 0) {
    Write-Host "==> Falha ao compilar addicon.exe (ícone não aplicado)." -ForegroundColor Yellow
  }
}
if ((Test-Path $AddIconExe) -and (Test-Path $IdeIco)) {
  & $AddIconExe "$Root\ide\HPHL_IDE.exe" $IdeIco
  if ($LASTEXITCODE -ne 0) {
    Write-Host "==> Falha ao aplicar ícone (addicon retornou $LASTEXITCODE)." -ForegroundColor Yellow
  }
} else {
  Write-Host "==> addicon.exe ou Hphl-IDE.ico ausente; pulando ícone." -ForegroundColor Yellow
}

# Ícone dos arquivos .hphl ao lado do exe (usado pela associação de arquivos).
$FileIco = "$Root\assets\HphlFile.ico"
if (Test-Path $FileIco) {
  Copy-Item -Force $FileIco "$Root\ide\HphlFile.ico"
  Write-Host "==> HphlFile.ico sincronizado em ide/." -ForegroundColor Green
} else {
  Write-Host "==> assets\HphlFile.ico não encontrado." -ForegroundColor Yellow
}
