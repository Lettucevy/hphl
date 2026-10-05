# tools/check_licm.ps1 -- Fase 1.2 do plano docs/CRASH_CONTAINMENT.md
# Auditoria anti-regressao do LICM de listas: garante que indexacao de lista
# invariante em laco canonico nao recarrega count/items no corpo do laco e que
# todo hphl_list_check e frio (seguido de unreachable). Custo zero em release:
# so inspeciona o .ll gerado, nao muda o codegen.
param(
  [string]$Hphlc = "compiler/bin/hphlc.exe",
  [string]$Fixture = "tests/scripts/licm_audit.hphl"
)
$ErrorActionPreference = "Stop"

$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("licm_audit_" + $PID + ".ll")
& $Hphlc --backend ir $Fixture -o $tmp 2>&1 | Out-Null
if (-not (Test-Path $tmp)) { Write-Host "FALHA: .ll nao gerado"; exit 1 }
$lines = Get-Content $tmp
Remove-Item $tmp -Force -ErrorAction SilentlyContinue

$fail = 0
# 1. Todo call a hphl_list_check deve ser frio (unreachable na proxima linha)
for ($i = 0; $i -lt $lines.Count; $i++) {
  if ($lines[$i] -match 'call void @hphl_list_check') {
    $next = ""
    if ($i + 1 -lt $lines.Count) { $next = $lines[$i + 1].Trim() }
    if ($next -ne "unreachable") {
      Write-Host ("FALHA: hphl_list_check quente na linha " + ($i + 1) + ": " + $lines[$i].Trim())
      $fail = 1
    }
  }
}
# 2. Nenhum reload de items (GEP i64 16) entre for.body e for.step
$inBody = $false
$bodyHasGep = 0
$hoistedGep = 0
foreach ($ln in $lines) {
  $t = $ln.Trim()
  if ($t -match '^for\.body\.\d+:$') { $inBody = $true; continue }
  if ($t -match '^for\.step\.\d+:$') { $inBody = $false; continue }
  if ($t -match 'getelementptr inbounds i8, ptr .+, i64 16') {
    if ($inBody) { $bodyHasGep++; }
    else { $hoistedGep++; }
  }
}
if ($bodyHasGep -gt 0) {
  Write-Host ("FALHA: items recarregado dentro do corpo do laco (" + $bodyHasGep + "x)")
  $fail = 1
}
if ($hoistedGep -lt 1) {
  Write-Host "FALHA: nenhum hoist de items no preheader (LICM desligado?)"
  $fail = 1
}
if ($fail -eq 0) { Write-Host "OK: LICM de listas integro (checks frios, items hoisted)." }
exit $fail
