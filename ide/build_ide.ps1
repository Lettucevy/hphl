# build_ide.ps1 - Compila a HP-HL IDE (100% Nativo em HP-HL)
param(
  [string]$Backend = "llvm",
  [int]$Opt = 2
)

$Hphlc = "C:\Projetos\HPHL\compiler\bin\hphlc.exe"
$Root = "C:\Projetos\HPHL"
$PkgDir = "C:\Projetos\HPHL\packages"

$env:HPHL_LIBDIR = "$PkgDir\imgui"
Write-Host "==> Compilando HP-HL IDE pre-release v0.2 (Dear ImGui + Vulkan 1.3 / DX11 + HP-HL)..." -ForegroundColor Cyan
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
# Gera .ico multi-resolução (16, 24, 32, 48, 64, 128, 256px) via System.Drawing
# para máxima nitidez no Explorer, barra de tarefas e título da janela.
function Convert-PngToMultiSizeIco {
  param([string]$SrcPng, [string]$DstIco)
  Add-Type -AssemblyName System.Drawing
  $srcImg = [System.Drawing.Image]::FromFile($SrcPng)
  $sizes = @(16, 24, 32, 48, 64, 128, 256)
  $frames = New-Object System.Collections.ArrayList
  try {
    foreach ($sz in $sizes) {
      $bmp = New-Object System.Drawing.Bitmap($sz, $sz, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
      $g = [System.Drawing.Graphics]::FromImage($bmp)
      $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
      $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
      $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
      $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
      $g.Clear([System.Drawing.Color]::Transparent)
      $g.DrawImage($srcImg, 0, 0, $sz, $sz)
      $g.Dispose()
      $ms = New-Object System.IO.MemoryStream
      $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
      $bmp.Dispose()
      [void]$frames.Add(@{ Size = $sz; Bytes = $ms.ToArray() })
      $ms.Dispose()
    }
  } finally {
    $srcImg.Dispose()
  }

  $fs = [System.IO.File]::Open($DstIco, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
  $bw = New-Object System.IO.BinaryWriter($fs)
  try {
    # ICONDIR: reserved(2)=0, type(2)=1, count(2)
    $bw.Write([UInt16]0)
    $bw.Write([UInt16]1)
    $bw.Write([UInt16]$frames.Count)
    $offset = 6 + ($frames.Count * 16)
    foreach ($fr in $frames) {
      $dim = if ($fr.Size -ge 256) { [byte]0 } else { [byte]$fr.Size }
      $bw.Write($dim)                       # width
      $bw.Write($dim)                       # height
      $bw.Write([byte]0)                    # colors
      $bw.Write([byte]0)                    # reserved
      $bw.Write([UInt16]1)                  # planes
      $bw.Write([UInt16]32)                 # bitcount
      $bw.Write([UInt32]$fr.Bytes.Length)   # bytesInRes
      $bw.Write([UInt32]$offset)            # imageOffset
      $offset += $fr.Bytes.Length
    }
    foreach ($fr in $frames) {
      $bw.Write($fr.Bytes)
    }
  } finally {
    $bw.Dispose()
    $fs.Dispose()
  }
}

$PngToIco = @(
  @("$Root\assets\Hphl-IDE.png", "$Root\assets\Hphl-IDE.ico"),
  @("$Root\assets\HphlFile.png", "$Root\assets\HphlFile.ico")
)
foreach ($Pair in $PngToIco) {
  if ((Test-Path $Pair[0]) -and (!(Test-Path $Pair[1]) -or ((Get-Item $Pair[0]).LastWriteTime -gt (Get-Item $Pair[1]).LastWriteTime))) {
    Write-Host "==> Regenerando $($Pair[1]) (multi-resolução) a partir do PNG..." -ForegroundColor Cyan
    try {
      Convert-PngToMultiSizeIco -SrcPng $Pair[0] -DstIco $Pair[1]
    } catch {
      Write-Host "==> Fallback para png2ico.py..." -ForegroundColor Yellow
      & python "$Root\tools\png2ico.py" $Pair[0] $Pair[1]
    }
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
