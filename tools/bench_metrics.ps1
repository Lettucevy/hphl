#!/usr/bin/env powershell
# tools/bench_metrics.ps1 — GATE-002: Objective Performance, Binary Size & ASM Instruction Counter
# Compiles and measures HP-HL (LLVM -O3, x64) vs C++ (GCC -O3) across bench/definitive/.

param(
    [int]$Runs = 3,
    [string]$OutJson = "",
    [switch]$ReleaseFlag
)

$ErrorActionPreference = "Continue"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RootDir   = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$Hphlc     = Join-Path $RootDir "compiler\bin\hphlc.exe"
$BenchDir  = Join-Path $RootDir "bench\definitive"
$OutDir    = Join-Path $BenchDir "_out_metrics"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$Gpp     = if (Test-Path "C:\msys64\ucrt64\bin\g++.exe") { "C:\msys64\ucrt64\bin\g++.exe" } else { "g++" }
$Objdump = if (Test-Path "C:\msys64\ucrt64\bin\llvm-objdump.exe") { "C:\msys64\ucrt64\bin\llvm-objdump.exe" }
           elseif (Test-Path "C:\msys64\ucrt64\bin\objdump.exe") { "C:\msys64\ucrt64\bin\objdump.exe" }
           else { $null }

function Measure-MedianMs {
    param([string]$Exe, [int]$Count = 3)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true

    # 1 warmup run
    $pw = [System.Diagnostics.Process]::Start($psi)
    $null = $pw.StandardOutput.ReadToEnd()
    $null = $pw.StandardError.ReadToEnd()
    $pw.WaitForExit()
    if ($pw.ExitCode -ne 0) { return -1 }

    $times = @()
    for ($i = 0; $i -lt $Count; $i++) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        $p = [System.Diagnostics.Process]::Start($psi)
        $outTask = $p.StandardOutput.ReadToEndAsync()
        $errTask = $p.StandardError.ReadToEndAsync()
        $p.WaitForExit()
        $sw.Stop()
        $null = $outTask.Result
        $null = $errTask.Result
        if ($p.ExitCode -ne 0) { return -1 }
        $times += $sw.Elapsed.TotalMilliseconds
    }
    $sorted = $times | Sort-Object
    return [math]::Round($sorted[[int]($sorted.Count / 2)], 2)
}

function Count-AsmInsns {
    param([string]$Exe, [string]$SymbolRegex)
    if (-not $Objdump -or -not (Test-Path $Exe)) { return -1 }
    $dump = & $Objdump -d $Exe 2>$null
    $inFn = $false
    $cnt = 0
    foreach ($line in $dump) {
        if ($line -match '^[0-9a-fA-F]+\s+<([^>]+)>:') {
            $sym = $Matches[1]
            $inFn = ($sym -match $SymbolRegex)
            continue
        }
        if ($inFn -and $line -match '^\s*[0-9a-fA-F]+:\s+([0-9a-fA-F]{2}\s+)+') {
            $cnt++
        }
    }
    return $cnt
}

$results = @()

# 1. Hello World binary size
$helloSrc = Join-Path $RootDir "tests\positive\hello.hphl"
if (Test-Path $helloSrc) {
    $helloLlvm = Join-Path $OutDir "hello_llvm.exe"
    $helloX64  = Join-Path $OutDir "hello_x64.exe"
    $llvmArgs  = @($helloSrc, "--backend", "llvm", "-O3", "-o", $helloLlvm)
    if ($ReleaseFlag) { $llvmArgs = @($helloSrc, "--release", "-o", $helloLlvm) }
    & $Hphlc @llvmArgs 2>&1 | Out-Null
    & $Hphlc $helloSrc --backend x64 -o $helloX64 2>&1 | Out-Null
    $szLlvm = if (Test-Path $helloLlvm) { (Get-Item $helloLlvm).Length } else { -1 }
    $szX64  = if (Test-Path $helloX64)  { (Get-Item $helloX64).Length } else { -1 }
    $results += [pscustomobject]@{
        Bench      = "hello_size"
        LlvmMs     = 0
        LlvmBytes  = $szLlvm
        LlvmInsns  = (Count-AsmInsns $helloLlvm '^(main|Main|hphl_Main)$')
        X64Ms      = 0
        X64Bytes   = $szX64
        CppMs      = 0
        CppBytes   = 0
    }
}

$cases = @(
    @{ Name="01_physics_particles"; Hphl="01_physics_particles.hphl"; Cpp="01_physics_particles.cpp"; Sym='Step' },
    @{ Name="02_matrix_transforms"; Hphl="02_matrix_transforms.hphl"; Cpp="02_matrix_transforms.cpp"; Sym='Mul|Transform|Mat4' },
    @{ Name="03_raytracer";         Hphl="03_raytracer.hphl";         Cpp="03_raytracer.cpp";         Sym='Sphere\.Hit|Vec3\.' },
    @{ Name="04_binary_trees";      Hphl="04_binary_trees.hphl";      Cpp="04_binary_trees.cpp";      Sym='bottomUpTree|itemCheck' },
    @{ Name="07_span_option_hot";   Hphl="07_span_option_hot.hphl";   Cpp="";                         Sym='FindAbove|MinMax' },
    @{ Name="08_ecs_soa_iter";      Hphl="08_ecs_soa_iter.hphl";      Cpp="";                         Sym='StepArrays' }
)

foreach ($c in $cases) {
    $src = Join-Path $BenchDir $c.Hphl
    if (-not (Test-Path $src)) { continue }
    $exeLlvm = Join-Path $OutDir ($c.Name + "_llvm.exe")
    $exeX64  = Join-Path $OutDir ($c.Name + "_x64.exe")
    $exeCpp  = Join-Path $OutDir ($c.Name + "_cpp.exe")
    Remove-Item $exeLlvm,$exeX64,$exeCpp -ErrorAction SilentlyContinue

    $llvmArgs = @($src, "--backend", "llvm", "-O3", "-o", $exeLlvm)
    if ($ReleaseFlag) { $llvmArgs = @($src, "--release", "-o", $exeLlvm) }
    & $Hphlc @llvmArgs 2>&1 | Out-Null
    $llvmMs    = if (Test-Path $exeLlvm) { Measure-MedianMs $exeLlvm $Runs } else { -1 }
    $llvmBytes = if (Test-Path $exeLlvm) { (Get-Item $exeLlvm).Length } else { -1 }
    $llvmInsns = if (Test-Path $exeLlvm) { Count-AsmInsns $exeLlvm $c.Sym } else { -1 }

    & $Hphlc $src --backend x64 -o $exeX64 2>&1 | Out-Null
    $x64Ms    = if (Test-Path $exeX64) { Measure-MedianMs $exeX64 $Runs } else { -1 }
    $x64Bytes = if (Test-Path $exeX64) { (Get-Item $exeX64).Length } else { -1 }

    $cppMs = 0; $cppBytes = 0
    if ($c.Cpp -ne "") {
        $cppSrc = Join-Path $BenchDir $c.Cpp
        if (Test-Path $cppSrc) {
            & $Gpp -O3 -std=c++17 $cppSrc -o $exeCpp 2>&1 | Out-Null
            if (Test-Path $exeCpp) {
                $cppMs    = Measure-MedianMs $exeCpp $Runs
                $cppBytes = (Get-Item $exeCpp).Length
            }
        }
    }

    $results += [pscustomobject]@{
        Bench      = $c.Name
        LlvmMs     = $llvmMs
        LlvmBytes  = $llvmBytes
        LlvmInsns  = $llvmInsns
        X64Ms      = $x64Ms
        X64Bytes   = $x64Bytes
        CppMs      = $cppMs
        CppBytes   = $cppBytes
    }
}

$results | Format-Table -AutoSize

# 3. GC Pacing Latency Distribution (09_game_frame_gc_pacing.hphl)
$pacingSrc = Join-Path $BenchDir "09_game_frame_gc_pacing.hphl"
$pacingSummary = @()
if (Test-Path $pacingSrc) {
    foreach ($bk in @("llvm", "x64")) {
        $exe = Join-Path $OutDir ("09_game_frame_gc_pacing_" + $bk + ".exe")
        Remove-Item $exe -ErrorAction SilentlyContinue
        if ($bk -eq "llvm") {
            $bArgs = if ($ReleaseFlag) { @($pacingSrc, "--release", "-o", $exe) } else { @($pacingSrc, "--backend", "llvm", "-O3", "-o", $exe) }
            & $Hphlc @bArgs 2>&1 | Out-Null
        } else {
            & $Hphlc $pacingSrc --backend x64 -o $exe 2>&1 | Out-Null
        }
        if (Test-Path $exe) {
            $outText = (& $exe 2>&1 | Out-String)
            if ($LASTEXITCODE -eq 0) {
                $fP50 = -1; $fP99 = -1; $fMax = -1; $missed8 = -1
                $sP50 = -1; $sP95 = -1; $sP99 = -1; $sMax = -1
                $majCyc = -1
                foreach ($ln in ($outText -split "`n")) {
                    if ($ln -match 'phase=frame_total.*p50_us=(\d+).*p99_us=(\d+).*max_us=(\d+).*missed_8ms=(\d+)') {
                        $fP50 = [int]$Matches[1]; $fP99 = [int]$Matches[2]; $fMax = [int]$Matches[3]; $missed8 = [int]$Matches[4]
                    }
                    if ($ln -match 'phase=gc_step_us.*p50_us=(\d+).*p95_us=(\d+).*p99_us=(\d+).*max_us=(\d+)') {
                        $sP50 = [int]$Matches[1]; $sP95 = [int]$Matches[2]; $sP99 = [int]$Matches[3]; $sMax = [int]$Matches[4]
                    }
                    if ($ln -match 'major_cycles=(\d+)') {
                        $majCyc = [int]$Matches[1]
                    }
                }
                $pacingSummary += [pscustomobject]@{
                    Bench       = "09_game_frame_gc_pacing"
                    Backend     = $bk
                    ExeBytes    = (Get-Item $exe).Length
                    FrameP50Us  = $fP50
                    FrameP99Us  = $fP99
                    FrameMaxUs  = $fMax
                    Missed8ms   = $missed8
                    StepP95Us   = $sP95
                    StepP99Us   = $sP99
                    StepMaxUs   = $sMax
                    MajorCycles = $majCyc
                }
            }
        }
    }
    if ($pacingSummary.Count -gt 0) {
        Write-Host "`n=== GC Pacing Latency (200k old, 600 frames @ 120 FPS, gc_step_us(300)) ===" -ForegroundColor Cyan
        $pacingSummary | Format-Table -AutoSize
    }
}

if ($OutJson -ne "") {
    $payload = [pscustomobject]@{
        Benchmarks = $results
        GcPacing   = $pacingSummary
    }
    $payload | ConvertTo-Json -Depth 4 | Set-Content -Path $OutJson -Encoding UTF8
    Write-Host "Saved JSON to $OutJson" -ForegroundColor Green
}
