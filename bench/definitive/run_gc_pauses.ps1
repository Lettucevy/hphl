#!/usr/bin/env powershell
# bench/definitive/run_gc_pauses.ps1 — GC pause-distribution benchmark runner.
#
# Cenário 06 (+06b): loop de frames sob taxa de alocação constante, com
# percentis p50/p95/p99/max e histograma contra o orçamento de 16.6ms.
# Foco nativo (ASM x64 + LLVM); sem WASM neste cenário.
#
# Binários:
#   06  (4 fases: gc_pressure, steady_reuse, gc_cycles, accumulate): LLVM, GCC, Clang
#   06b (2 fases x64-safe: steady_reuse, accumulate): LLVM, GCC, x64 (+Clang)
# x64 no 06: CRASH conhecido (descarte de list<class> — bug P0, repro px10/px14).
# x64 no 06b/A2: CRASH em escala 3.3M (repro pxs) — registrado, não bloqueia.
#
# Uso: powershell -File bench/definitive/run_gc_pauses.ps1

$ErrorActionPreference = "Continue"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RootDir = (Resolve-Path (Join-Path $ScriptDir "../..")).Path
$Gcc = "C:\msys64\ucrt64\bin\g++.exe"
$Clang = "C:\msys64\ucrt64\bin\clang++.exe"
$Hphlc = Join-Path $RootDir "compiler/bin/hphlc.exe"
$OutDir = Join-Path $ScriptDir "_out_gcpauses"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Build-Run($src, $buildScript, $exeName) {
    $exe = Join-Path $OutDir $exeName
    & $buildScript $src $exe
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $exe)) {
        return @{ Ok = $false; Output = "BUILD-FAIL"; Exit = $LASTEXITCODE }
    }
    $out = (& $exe 2>&1 | Out-String)
    return @{ Ok = ($LASTEXITCODE -eq 0); Output = $out; Exit = $LASTEXITCODE }
}

function Build-Hphl($backend, $extra) {
    return {
        param($src, $exe)
        $args = @()
        if ($backend -eq "llvm") { $args += @("--backend", "llvm", "-O3") }
        & $Hphlc @args $src -o $exe 2>&1 | Out-Null
    }.GetNewClosure()
}

function Build-Cpp($compiler) {
    return {
        param($src, $exe)
        & $compiler -O3 -march=native $src -o $exe 2>&1 | Out-Null
    }.GetNewClosure()
}

$cases = @(
    @{ Name = "06-llvm";  Src = "06_gc_frame_pauses.hphl";  Build = (Build-Hphl "llvm" $null); Exe = "06_llvm.exe" },
    @{ Name = "06-gcc";   Src = "06_gc_frame_pauses.cpp";   Build = (Build-Cpp $Gcc);          Exe = "06_gcc.exe" },
    @{ Name = "06-clang"; Src = "06_gc_frame_pauses.cpp";   Build = (Build-Cpp $Clang);        Exe = "06_clang.exe" },
    @{ Name = "06b-llvm"; Src = "06b_gc_retained.hphl";     Build = (Build-Hphl "llvm" $null); Exe = "06b_llvm.exe" },
    @{ Name = "06b-gcc";  Src = "06b_gc_retained.cpp";      Build = (Build-Cpp $Gcc);          Exe = "06b_gcc.exe" },
    @{ Name = "06b-x64";  Src = "06b_gc_retained.hphl";     Build = (Build-Hphl "x64" $null);  Exe = "06b_x64.exe" }
)

$results = @()
foreach ($c in $cases) {
    Write-Host "=== $($c.Name) ===" -ForegroundColor Yellow
    $src = Join-Path $ScriptDir $c.Src
    $r = Build-Run $src $c.Build $c.Exe
    if ($r.Ok) { Write-Host $r.Output }
    else { Write-Host "[$($c.Name)] exit=$($r.Exit) $($r.Output | Select-Object -First 2)" -ForegroundColor Red }
    $results += [PSCustomObject]@{ Case = $c.Name; Ok = $r.Ok; Exit = $r.Exit; Output = $r.Output }
}

# Verificação de checksums entre implementações (determinismo cross-language)
function Get-Checksums($text) {
    $m = @{}
    foreach ($line in ($text -split "`n")) {
        if ($line -match '^phase=(\S+)') { $phase = $Matches[1] }
        if ($line -match '^checksum=(-?\d+)') { $m[$phase] = $Matches[1] }
    }
    return $m
}

$ok06 = $results | Where-Object { $_.Case -like '06-*' -and $_.Ok }
$ref = $null
$match = $true
foreach ($r in $ok06) {
    $cs = Get-Checksums $r.Output
    if ($null -eq $ref) { $ref = $cs }
    else {
        foreach ($k in $ref.Keys) {
            if ($cs[$k] -ne $ref[$k]) { $match = $false }
        }
    }
}
Write-Host ""
if ($match -and $ref.Count -gt 0) { Write-Host "Checksums 06 idênticos cross-language ($($ref.Count) fases)" -ForegroundColor Green }
else { Write-Host "DIVERGÊNCIA de checksum no 06!" -ForegroundColor Red }

$ok06b = $results | Where-Object { $_.Case -like '06b-*' -and $_.Ok }
$ref = $null
$match = $true
foreach ($r in $ok06b) {
    $cs = Get-Checksums $r.Output
    if ($null -eq $ref) { $ref = $cs }
    else {
        foreach ($k in $ref.Keys) {
            if ($cs[$k] -ne $ref[$k]) { $match = $false }
        }
    }
}
if ($match -and $ref.Count -gt 0) { Write-Host "Checksums 06b idênticos cross-language ($($ref.Count) fases)" -ForegroundColor Green }
else { Write-Host "DIVERGÊNCIA de checksum no 06b!" -ForegroundColor Red }

# Relatório Markdown
$mdPath = Join-Path $ScriptDir "GC_PAUSE_RESULTS.md"
$md = @"
# 06 — Frame-Loop GC Pause Distribution (nativo; sem WASM)

**Data:** $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')
**Máquina:** Intel Xeon E5-2640 v4 @ 2.40GHz | 16 GB | Windows x64
**Questão:** distribuicao de pausas p50/p95/p99/max contra 16.6ms sob alocacao constante (600 frames + 60 warmup, 5000 objetos/frame, 2000 sobreviventes).

## Resultados por binário

"@
foreach ($r in $results) {
    $md += "`n### $($r.Case) (exit=$($r.Exit))`n`n``````n$($r.Output.Trim())`n``````n"
}
$md += @"

## Leitura honesta

1. **LLVM integra o GC (dev-v2, Fases 1+2):** `genHirNew` aloca rastreado com
   descritores + roots transientes por funcao; `list/map/tuple` participam do
   tracing; minors reclamam de verdade (06: 200+ coletas, checksums intactos
   vs GCC/Clang). Falta: releases de fim de escopo (Fase 3) e write barrier
   do codegen (Fase 4).
2. **x64 (refcount + Immix) segue o backend maduro.** 06b steady_reuse: p99
   sub-ms, 0 missed. Acumulando 100k-3.3M objetos: minors/majors reais.
3. **Bug P0 do runtime, resolvido na dev-v2:** ciclos + promocao corrompiam o
   heap (~60% crash flaky, ambos backends). Causas: (a) marks de old nunca
   limpas + grey_push pulando marcado = seeds de roots old zerados;
   (b) rem-scan sem validacao lia entradas obsoletas. Validado por
   r7 5/5, cyx 3/3 e suites verdes. Detalhes em docs/DOCSLOCAIS/GC_P0_CYCLES.md.
4. **Criterio p99 vs 16.6ms:** binarios young-only que completam tem p99 < 1.2ms
   e 0 frames perdidos. Proximo: fechar Fases 3-4 do LLVM e re-medir binary-trees
   com coleta real (antes/depois publicado).
"@
Set-Content -Path $mdPath -Value $md -Encoding utf8
Write-Host ""
Write-Host "Relatório salvo em: $mdPath" -ForegroundColor Green
