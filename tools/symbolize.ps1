# tools/symbolize.ps1 -- Fase 0 do plano docs/CRASH_CONTAINMENT.md
# Uso: powershell -File tools/symbolize.ps1 [crash.log] [-Exe caminho/do.exe]
param(
  [string]$CrashLog = "crash.log",
  [string]$Exe = ""
)
$ErrorActionPreference = "Continue"

if (-not (Test-Path $CrashLog)) {
  $alt = Join-Path "ide" "crash.log"
  if (Test-Path $alt) { $CrashLog = $alt }
}
if (-not (Test-Path $CrashLog)) {
  Write-Host "crash.log nao encontrado. Rode o programa que crashou e tente de novo."
  exit 2
}

$text = Get-Content $CrashLog -Raw
function Get-Field($name) {
  $m = [regex]::Match($text, "(?m)^\s*" + $name + "\s*:\s*(.+?)\s*$")
  if ($m.Success) { return $m.Groups[1].Value.Trim() }
  return ""
}

$cls     = Get-Field "Classification"
$code    = Get-Field "ExceptionCode"
$src     = Get-Field "SourceLocation"
$ripOff  = Get-Field "RIP Offset"
$fault   = Get-Field "FaultAddress"
$access  = Get-Field "AccessType"
$faultPg = Get-Field "FaultPage"
$module  = Get-Field "Module"
$hm      = [regex]::Match($text, "(?m)^Hint:\s*(.+)$")
$hint    = ""
if ($hm.Success) { $hint = $hm.Groups[1].Value }

Write-Host "=== HP-HL symbolize (Fase 0) ==="
Write-Host ("Log:            " + $CrashLog)
Write-Host ("Codigo:         " + $code)
if ($cls) { Write-Host ("Classe:         " + $cls) }
else { Write-Host "Classe:         (log v1 legado -- recompile o runtime para v2)" }
Write-Host ("SourceLocation: " + $src)
Write-Host ("RIP Offset:     " + $ripOff)
Write-Host ("FaultAddress:   " + $fault + "  Access: " + $access)
Write-Host ("FaultPage:      " + $faultPg)
Write-Host ("Modulo:         " + $module)
if ($hint) { Write-Host ("Hint runtime:   " + $hint) }
Write-Host ""

if ($cls -eq "NULL_DEREF") {
  Write-Host "-> Dereferencia de nulo (fault abaixo de 64KB)."
  Write-Host "   1. Rode com HPHL_SAFE=1 ou -O0 para pegar linha exata."
  Write-Host "   2. Suspeitos: FFI retornando null, lista/mapa vazio, campo nao inicializado."
} elseif ($cls -eq "STACK_OVERFLOW") {
  Write-Host "-> Stack esgotada (0xC00000FD)."
  Write-Host "   1. Procure recursao sem caso base ou alloca em loop quente."
  Write-Host "   2. Padrao que resolve: isolar o corpo do frame em funcao Step/DrawFrame."
  Write-Host "   3. No backend x64, alloca maior que 4KB precisa de probe (Fase 1)."
} elseif ($cls -eq "HEAP_OOB_UNCOMMITTED") {
  Write-Host "-> Fault em pagina nao-comprometida (gap entre segmentos)."
  Write-Host "   1. Suspeito 1: scan conservador do GC lendo p-8 sem VirtualQuery."
  Write-Host "   2. Suspeito 2: indice negativo ou OOB (RDI pequeno no log)."
  Write-Host "   3. Suspeito 3: thread-cache com hdr do bin em vez do tamanho real."
} elseif ($cls -eq "STACK_GUARD_OR_OOB") {
  Write-Host "-> Fault perto da stack: guard page ou OOB com indice proximo ao RSP."
  Write-Host "   Verifique arrays e alloca na stack e limite de frame por funcao."
} elseif ($cls -eq "ACCESS_VIOLATION") {
  Write-Host "-> Access violation em pagina COMMITTED: use-after-free provavel."
  Write-Host "   Rode com HPHL_SAFE=1 (fill CD/DD da Fase 2) para gritar no uso apos free."
} elseif ($cls -eq "HEAP_CORRUPTION") {
  Write-Host "-> Heap do Windows detectou corrupcao (0xC0000374)."
  Write-Host "   Suspeito: escrita OOB em bloco do thread-cache ou double-free."
} else {
  if (-not $cls) {
    Write-Host "-> Log legado (v1): sem Classification e FaultAddress."
    Write-Host "   Recompile o runtime (tools/build.ps1) e reproduza para ganhar o v2."
  } else {
    Write-Host "-> Classe desconhecida: trate como ACCESS_VIOLATION ate prova em contrario."
  }
}
Write-Host ""

$exePath = $Exe
if ((-not $exePath) -and $module -and (Test-Path $module)) { $exePath = $module }
if ($ripOff -and $exePath -and (Test-Path $exePath)) {
  $off = $ripOff -replace '^0x',''
  Write-Host ("Tentando resolver " + $ripOff + " em " + $exePath + " via objdump...")
  $od = Get-Command objdump -ErrorAction SilentlyContinue
  if ($od) {
    try {
      $target = [Convert]::ToUInt64($off, 16)
      $best = ""
      $bestAddr = [UInt64]0
      $lines = & objdump -d $exePath 2>$null
      foreach ($ln in $lines) {
        $m2 = [regex]::Match($ln, '^\s*([0-9a-f]+)\s+<([^>]+)>:$')
        if ($m2.Success) {
          $a = [Convert]::ToUInt64($m2.Groups[1].Value, 16)
          if (($a -le $target) -and ($a -ge $bestAddr)) {
            $bestAddr = $a
            $best = $m2.Groups[2].Value
          }
        }
      }
      if ($best) { Write-Host ("Simbolo mais proximo: <" + $best + ">") }
      else { Write-Host "Nenhum simbolo encontrado (binario sem -g ou stripped)." }
    } catch {
      Write-Host "Falha ao converter offset."
    }
  } else {
    Write-Host "objdump nao esta no PATH; instale MinGW binutils para resolucao automatica."
  }
} else {
  Write-Host "Dica: passe -Exe caminho/do.exe para tentar resolver o RIP Offset em simbolo."
}
Write-Host ""
Write-Host "Checklist Fase 0:"
Write-Host " [1] Este log tem Classification? Se nao, rebuild do runtime pendente."
Write-Host " [2] SourceLocation e exata (arquivo:linha) ou so modulo?"
Write-Host " [3] FaultPage diz FREE ou RESERVE? Entao e gap nao-comprometido."
