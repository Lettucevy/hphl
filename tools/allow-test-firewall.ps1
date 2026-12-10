# tools/allow-test-firewall.ps1 — libera o firewall para os testes com socket.
#
# POR QUE: todo executável novo que abre socket (bind) dispara o prompt do
# Firewall do Windows. Os checks de rede (NetCheck, DeltaCheck, testes de
# socket do HPHL) compilam um .exe a cada run — aceitar um por um não escala.
#
# O QUE FAZ: cria 2 regras (in/out) liberando UDP+TCP na faixa de portas dos
# testes (41000-42000: engine usa 41300-41601, HPHL usa 41900-41904).
# Regra por PORTA vale para qualquer .exe, então nenhum teste futuro pede
# aceite de novo.
#
# COMO USAR: botão direito > "Executar com PowerShell" NÃO basta — precisa
# elevação. Botão direito no PowerShell > "Executar como administrador",
# depois:  powershell -ExecutionPolicy Bypass -File tools\allow-test-firewall.ps1
#
# REVERSÃO: netsh advfirewall firewall delete rule name="HPHL-tests"

param(
  [int]$From = 41000,
  [int]$To = 42000
)

$ErrorActionPreference = "Stop"

# exige admin (sem ele o netsh falha com "access denied")
$isAdmin = ([Security.Principal.WindowsPrincipal] `
  [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole( `
  [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
  Write-Host "ERRO: rode como Administrador (botao direito > Executar como administrador)." -ForegroundColor Red
  exit 1
}

$range = "$From-$To"
foreach ($dir in @("in", "out")) {
  foreach ($proto in @("UDP", "TCP")) {
    $name = "HPHL-tests-$dir-$proto"
    netsh advfirewall firewall delete rule name="$name" 2>&1 | Out-Null
    netsh advfirewall firewall add rule name="$name" dir=$dir action=allow `
      protocol=$proto localport=$range `
      description="HP-HL/ProkionEngine: testes com socket (loopback + LAN)" | Out-Null
    Write-Host "ok: $name ($dir $proto $range)" -ForegroundColor Green
  }
}
Write-Host "Pronto. Nenhum teste nessa faixa de portas deve pedir aceite." -ForegroundColor Green
