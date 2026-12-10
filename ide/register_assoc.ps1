# register_assoc.ps1 - Associa arquivos .hphl à HP-HL IDE (somente HKCU, sem admin).
#
# Uso:
#   powershell -ExecutionPolicy Bypass -File .\ide\register_assoc.ps1
#   powershell -ExecutionPolicy Bypass -File .\ide\register_assoc.ps1 -Unregister
#
# Cria em HKEY_CURRENT_USER\Software\Classes:
#   .hphl                          -> ProgID HPHLIDE.Document (+ OpenWithProgids)
#   HPHLIDE.Document               -> "HP-HL Source File", ícone HphlFile.ico,
#                                     shell\open\command -> HPHL_IDE.exe "%1"
#   Applications\HPHL_IDE.exe      -> FriendlyAppName + SupportedTypes (.hphl)
#                                     (diálogo "Abrir com")
param(
  [switch]$Unregister
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent $PSScriptRoot
$IdeExe = Join-Path $Root "ide\HPHL_IDE.exe"
$FileIco = Join-Path $Root "ide\HphlFile.ico"
if (!(Test-Path $FileIco)) {
  $FileIco = Join-Path $Root "assets\HphlFile.ico"
}

$Classes = "HKCU:\Software\Classes"
$ProgId = "HPHLIDE.Document"

function Remove-Key([string]$path) {
  if (Test-Path $path) { Remove-Item -Recurse -Force $path }
}

if ($Unregister) {
  Write-Host "==> Removendo associação .hphl ..." -ForegroundColor Cyan
  Remove-Key "$Classes\.hphl"
  Remove-Key "$Classes\$ProgId"
  Remove-Key "$Classes\Applications\HPHL_IDE.exe"
  Write-Host "==> Associação removida." -ForegroundColor Green
  exit 0
}

if (!(Test-Path $IdeExe)) {
  Write-Host "==> ERRO: HPHL_IDE.exe não encontrado. Compile primeiro com ide\build_ide.ps1." -ForegroundColor Red
  exit 1
}
if (!(Test-Path $FileIco)) {
  Write-Host "==> ERRO: HphlFile.ico não encontrado (ide/ nem assets/)." -ForegroundColor Red
  exit 1
}

Write-Host "==> Registrando .hphl -> HP-HL IDE ..." -ForegroundColor Cyan
Write-Host "    EXE: $IdeExe"
Write-Host "    ICO: $FileIco"

# 1. Extensão -> ProgID
New-Item -Path "$Classes\.hphl" -Force | Out-Null
Set-ItemProperty -Path "$Classes\.hphl" -Name "(default)" -Value $ProgId
New-Item -Path "$Classes\.hphl\OpenWithProgids" -Force | Out-Null
New-ItemProperty -Path "$Classes\.hphl\OpenWithProgids" -Name $ProgId -Value ([byte[]]@()) -PropertyType Binary -Force | Out-Null

# 2. ProgID: descrição + ícone + comando abrir
New-Item -Path "$Classes\$ProgId" -Force | Out-Null
Set-ItemProperty -Path "$Classes\$ProgId" -Name "(default)" -Value "HP-HL Source File"
New-Item -Path "$Classes\$ProgId\DefaultIcon" -Force | Out-Null
Set-ItemProperty -Path "$Classes\$ProgId\DefaultIcon" -Name "(default)" -Value ("`"$FileIco`",0")
New-Item -Path "$Classes\$ProgId\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "$Classes\$ProgId\shell\open\command" -Name "(default)" -Value ("`"$IdeExe`" `"%1`"")

# 3. Entrada Applications (diálogo "Abrir com")
New-Item -Path "$Classes\Applications\HPHL_IDE.exe" -Force | Out-Null
Set-ItemProperty -Path "$Classes\Applications\HPHL_IDE.exe" -Name "FriendlyAppName" -Value "HP-HL IDE"
New-Item -Path "$Classes\Applications\HPHL_IDE.exe\SupportedTypes" -Force | Out-Null
New-ItemProperty -Path "$Classes\Applications\HPHL_IDE.exe\SupportedTypes" -Name ".hphl" -Value "" -Force | Out-Null

# 4. Avisar o Explorer para recarregar ícones/associações imediatamente
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class ShellNotify {
  [DllImport("shell32.dll")]
  public static extern void SHChangeNotify(int wEventId, uint uFlags, IntPtr dwItem1, IntPtr dwItem2);
}
"@
[ShellNotify]::SHChangeNotify(0x08000000, 0, [IntPtr]::Zero, [IntPtr]::Zero)

Write-Host "==> Pronto! Duplo clique num .hphl abre a HP-HL IDE." -ForegroundColor Green
Write-Host "    Para desfazer: .\ide\register_assoc.ps1 -Unregister"
