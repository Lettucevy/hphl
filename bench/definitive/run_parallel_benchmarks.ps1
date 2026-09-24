# bench/definitive/run_parallel_benchmarks.ps1
# Suite de Benchmark Multi-Thread Definitivo: HP-HL vs C++ (OpenMP) vs C# (Parallel.For) vs Java (Parallel Streams)
# Hardware: Intel Xeon E5-2640 v4 @ 2.40GHz (10C/20T) | 16 GB RAM | Windows x64

$ErrorActionPreference = "Continue"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RootDir = (Resolve-Path (Join-Path $ScriptDir "../..")).Path

$Gcc = "C:\msys64\ucrt64\bin\g++.exe"
$Hphlc = Join-Path $RootDir "compiler/bin/hphlc.exe"
$Java = "C:\Program Files\Eclipse Adoptium\jdk-25.0.3.9-hotspot\bin\java.exe"
$Javac = "C:\Program Files\Eclipse Adoptium\jdk-25.0.3.9-hotspot\bin\javac.exe"
$JavaDir = Join-Path $ScriptDir "java"

Write-Host "========================================================================" -ForegroundColor Cyan
Write-Host "   HP-HL vs C++ vs C# vs Java -- MULTI-THREAD BENCHMARK v1.0.0" -ForegroundColor Cyan
Write-Host "========================================================================" -ForegroundColor Cyan
Write-Host "Ambiente:         Intel(R) Xeon(R) CPU E5-2640 v4 @ 2.40GHz (10C/20T) | 16 GB | Win x64"
Write-Host "C++ (GCC+OMP):    GCC 16.1.0 (-O3 -march=native -fopenmp)"
Write-Host "HP-HL:            hphlc v1.0.0 (--backend llvm -O3, parallel foreach)"
Write-Host "C# (.NET):        .NET 10.0.301 (Release / Parallel.For)"
Write-Host "Java (JVM):       Adoptium OpenJDK 25.0.3 LTS (Parallel Streams)"
Write-Host ""

# ==========================================================================
# 1. Parallel Mandelbrot (1200x1200, maxIter=200)
# ==========================================================================
Write-Host ""
Write-Host "------------------------------------------------------------------------" -ForegroundColor Yellow
Write-Host "[par_mandelbrot] Mandelbrot 1200x1200 Paralelo" -ForegroundColor Yellow
Write-Host "------------------------------------------------------------------------" -ForegroundColor Yellow

# Compile
Write-Host "  -> Compilando C++ GCC+OpenMP..."
& $Gcc -O3 -march=native -fopenmp (Join-Path $ScriptDir "test_par_mandel.cpp") -o (Join-Path $ScriptDir "par_mandel_omp.exe")

Write-Host "  -> Compilando HP-HL LLVM (parallel foreach)..."
& $Hphlc --backend llvm -O3 (Join-Path $ScriptDir "test_par_mandel.hphl") -o (Join-Path $ScriptDir "par_mandel_hphl.exe") 2>$null

# C#
$CsParDir = Join-Path $ScriptDir "csharp_parallel"
$CsParExe = Join-Path $CsParDir "bin/Release/net10.0/ParallelBenchmark.exe"
if (Test-Path (Join-Path $CsParDir "ParallelBenchmark.csproj")) {
    Write-Host "  -> Compilando C# (.NET 10 Parallel.For)..."
    & dotnet build (Join-Path $CsParDir "ParallelBenchmark.csproj") -c Release --nologo 2>$null | Out-Null
}

# Java
if (Test-Path (Join-Path $JavaDir "ParallelBenchmark.java")) {
    Write-Host "  -> Compilando Java (Parallel Streams)..."
    & $Javac -d $JavaDir (Join-Path $JavaDir "ParallelBenchmark.java") 2>$null
}

# Warm-up
Write-Host "  -> Aquecimento..."
& (Join-Path $ScriptDir "par_mandel_omp.exe") | Out-Null
& (Join-Path $ScriptDir "par_mandel_hphl.exe") | Out-Null
if (Test-Path $CsParExe) { & $CsParExe par_mandelbrot | Out-Null }
if (Test-Path (Join-Path $JavaDir "ParallelBenchmark.class")) { & $Java -cp $JavaDir ParallelBenchmark par_mandelbrot | Out-Null }

# Measure
Write-Host "  -> Medindo 4 execucoes..."
$tOmp = @(); $tHphl = @(); $tCs = @(); $tJava = @()

for ($i = 0; $i -lt 4; $i++) {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & (Join-Path $ScriptDir "par_mandel_omp.exe") | Out-Null
    $sw.Stop(); $tOmp += $sw.Elapsed.TotalMilliseconds

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & (Join-Path $ScriptDir "par_mandel_hphl.exe") | Out-Null
    $sw.Stop(); $tHphl += $sw.Elapsed.TotalMilliseconds

    if (Test-Path $CsParExe) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        & $CsParExe par_mandelbrot | Out-Null
        $sw.Stop(); $tCs += $sw.Elapsed.TotalMilliseconds
    }

    if (Test-Path (Join-Path $JavaDir "ParallelBenchmark.class")) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        & $Java -cp $JavaDir ParallelBenchmark par_mandelbrot | Out-Null
        $sw.Stop(); $tJava += $sw.Elapsed.TotalMilliseconds
    }
}

$medOmp  = ($tOmp  | Sort-Object)[1]
$medHphl = ($tHphl | Sort-Object)[1]
$medCs   = if ($tCs.Count -gt 0)   { ($tCs   | Sort-Object)[1] } else { "N/A" }
$medJava = if ($tJava.Count -gt 0) { ($tJava | Sort-Object)[1] } else { "N/A" }

Write-Host ""
Write-Host "  [par_mandelbrot] Resultados (mediana de 4, ms):" -ForegroundColor Green
Write-Host ("    C++ (GCC+OMP):   {0:N1} ms" -f $medOmp)
Write-Host ("    HP-HL parallel:  {0:N1} ms" -f $medHphl)
Write-Host ("    C# Parallel.For: {0} ms" -f $(if ($medCs -ne "N/A") { "{0:N1}" -f $medCs } else { "N/A" }))
Write-Host ("    Java Par.Stream: {0} ms" -f $(if ($medJava -ne "N/A") { "{0:N1}" -f $medJava } else { "N/A" }))

# ==========================================================================
# 2. Parallel Raytracer (800x800, 3 esferas)
# ==========================================================================
Write-Host ""
Write-Host "------------------------------------------------------------------------" -ForegroundColor Yellow
Write-Host "[par_raytracer] Raytracer 800x800 Paralelo" -ForegroundColor Yellow
Write-Host "------------------------------------------------------------------------" -ForegroundColor Yellow

Write-Host "  -> Compilando C++ GCC+OpenMP..."
& $Gcc -O3 -march=native -fopenmp (Join-Path $ScriptDir "test_par_raytracer.cpp") -o (Join-Path $ScriptDir "par_raytracer_omp.exe")

Write-Host "  -> Compilando HP-HL LLVM (parallel foreach)..."
& $Hphlc --backend llvm -O3 (Join-Path $ScriptDir "test_par_raytracer.hphl") -o (Join-Path $ScriptDir "par_raytracer_hphl.exe") 2>$null

# Warm-up
Write-Host "  -> Aquecimento..."
& (Join-Path $ScriptDir "par_raytracer_omp.exe") | Out-Null
& (Join-Path $ScriptDir "par_raytracer_hphl.exe") | Out-Null
if (Test-Path $CsParExe) { & $CsParExe par_raytracer | Out-Null }
if (Test-Path (Join-Path $JavaDir "ParallelBenchmark.class")) { & $Java -cp $JavaDir ParallelBenchmark par_raytracer | Out-Null }

# Measure
Write-Host "  -> Medindo 4 execucoes..."
$tOmp2 = @(); $tHphl2 = @(); $tCs2 = @(); $tJava2 = @()

for ($i = 0; $i -lt 4; $i++) {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & (Join-Path $ScriptDir "par_raytracer_omp.exe") | Out-Null
    $sw.Stop(); $tOmp2 += $sw.Elapsed.TotalMilliseconds

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & (Join-Path $ScriptDir "par_raytracer_hphl.exe") | Out-Null
    $sw.Stop(); $tHphl2 += $sw.Elapsed.TotalMilliseconds

    if (Test-Path $CsParExe) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        & $CsParExe par_raytracer | Out-Null
        $sw.Stop(); $tCs2 += $sw.Elapsed.TotalMilliseconds
    }

    if (Test-Path (Join-Path $JavaDir "ParallelBenchmark.class")) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        & $Java -cp $JavaDir ParallelBenchmark par_raytracer | Out-Null
        $sw.Stop(); $tJava2 += $sw.Elapsed.TotalMilliseconds
    }
}

$medOmp2  = ($tOmp2  | Sort-Object)[1]
$medHphl2 = ($tHphl2 | Sort-Object)[1]
$medCs2   = if ($tCs2.Count -gt 0)   { ($tCs2   | Sort-Object)[1] } else { "N/A" }
$medJava2 = if ($tJava2.Count -gt 0) { ($tJava2 | Sort-Object)[1] } else { "N/A" }

Write-Host ""
Write-Host "  [par_raytracer] Resultados (mediana de 4, ms):" -ForegroundColor Green
Write-Host ("    C++ (GCC+OMP):   {0:N1} ms" -f $medOmp2)
Write-Host ("    HP-HL parallel:  {0:N1} ms" -f $medHphl2)
Write-Host ("    C# Parallel.For: {0} ms" -f $(if ($medCs2 -ne "N/A") { "{0:N1}" -f $medCs2 } else { "N/A" }))
Write-Host ("    Java Par.Stream: {0} ms" -f $(if ($medJava2 -ne "N/A") { "{0:N1}" -f $medJava2 } else { "N/A" }))

# ==========================================================================
# 3. Parallel Channel (1M mensagens, Produtor/Consumidor)
# ==========================================================================
Write-Host ""
Write-Host "------------------------------------------------------------------------" -ForegroundColor Yellow
Write-Host "[par_channel] 1M Mensagens Channel<T> (Produtor/Consumidor)" -ForegroundColor Yellow
Write-Host "------------------------------------------------------------------------" -ForegroundColor Yellow

Write-Host "  -> Compilando C++..."
& $Gcc -O3 -march=native (Join-Path $ScriptDir "test_par_channel.cpp") -o (Join-Path $ScriptDir "par_channel_cpp.exe")

Write-Host "  -> Compilando HP-HL LLVM (channel<int> + spawn)..."
& $Hphlc --backend llvm -O3 (Join-Path $ScriptDir "test_par_channel.hphl") -o (Join-Path $ScriptDir "par_channel_hphl.exe") 2>$null

# Warm-up
Write-Host "  -> Aquecimento..."
& (Join-Path $ScriptDir "par_channel_cpp.exe") | Out-Null
& (Join-Path $ScriptDir "par_channel_hphl.exe") | Out-Null
if (Test-Path $CsParExe) { & $CsParExe par_channel | Out-Null }
if (Test-Path (Join-Path $JavaDir "ParallelBenchmark.class")) { & $Java -cp $JavaDir ParallelBenchmark par_channel | Out-Null }

# Measure
Write-Host "  -> Medindo 4 execucoes..."
$tCpp3 = @(); $tHphl3 = @(); $tCs3 = @(); $tJava3 = @()

for ($i = 0; $i -lt 4; $i++) {
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & (Join-Path $ScriptDir "par_channel_cpp.exe") | Out-Null
    $sw.Stop(); $tCpp3 += $sw.Elapsed.TotalMilliseconds

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    & (Join-Path $ScriptDir "par_channel_hphl.exe") | Out-Null
    $sw.Stop(); $tHphl3 += $sw.Elapsed.TotalMilliseconds

    if (Test-Path $CsParExe) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        & $CsParExe par_channel | Out-Null
        $sw.Stop(); $tCs3 += $sw.Elapsed.TotalMilliseconds
    }

    if (Test-Path (Join-Path $JavaDir "ParallelBenchmark.class")) {
        $sw = [System.Diagnostics.Stopwatch]::StartNew()
        & $Java -cp $JavaDir ParallelBenchmark par_channel | Out-Null
        $sw.Stop(); $tJava3 += $sw.Elapsed.TotalMilliseconds
    }
}

$medCpp3  = ($tCpp3  | Sort-Object)[1]
$medHphl3 = ($tHphl3 | Sort-Object)[1]
$medCs3   = if ($tCs3.Count -gt 0)   { ($tCs3   | Sort-Object)[1] } else { "N/A" }
$medJava3 = if ($tJava3.Count -gt 0) { ($tJava3 | Sort-Object)[1] } else { "N/A" }

Write-Host ""
Write-Host "  [par_channel] Resultados (mediana de 4, ms):" -ForegroundColor Green
Write-Host ("    C++ (std::thread): {0:N1} ms" -f $medCpp3)
Write-Host ("    HP-HL channel:     {0:N1} ms" -f $medHphl3)
Write-Host ("    C# Channels:       {0} ms" -f $(if ($medCs3 -ne "N/A") { "{0:N1}" -f $medCs3 } else { "N/A" }))
Write-Host ("    Java ArrayBlockQ:  {0} ms" -f $(if ($medJava3 -ne "N/A") { "{0:N1}" -f $medJava3 } else { "N/A" }))

# ==========================================================================
# Resumo Final
# ==========================================================================
Write-Host ""
Write-Host "========================================================================" -ForegroundColor Cyan
Write-Host "   RESUMO MULTI-THREAD (mediana de 4 execucoes, ms)" -ForegroundColor Cyan
Write-Host "========================================================================" -ForegroundColor Cyan
Write-Host ""
Write-Host ("  {0,-30} {1,12} {2,12} {3,12} {4,12}" -f "Benchmark", "C++", "HP-HL", "C#", "Java")
Write-Host ("  {0,-30} {1,12} {2,12} {3,12} {4,12}" -f ("-" * 30), ("-" * 12), ("-" * 12), ("-" * 12), ("-" * 12))
Write-Host ("  {0,-30} {1,12:N1} {2,12:N1} {3,12} {4,12}" -f "par_mandelbrot (1200x1200)", $medOmp, $medHphl, $(if ($medCs -ne "N/A") { "{0:N1}" -f $medCs } else { "N/A" }), $(if ($medJava -ne "N/A") { "{0:N1}" -f $medJava } else { "N/A" }))
Write-Host ("  {0,-30} {1,12:N1} {2,12:N1} {3,12} {4,12}" -f "par_raytracer (800x800)", $medOmp2, $medHphl2, $(if ($medCs2 -ne "N/A") { "{0:N1}" -f $medCs2 } else { "N/A" }), $(if ($medJava2 -ne "N/A") { "{0:N1}" -f $medJava2 } else { "N/A" }))
Write-Host ("  {0,-30} {1,12:N1} {2,12:N1} {3,12} {4,12}" -f "par_channel (1M mensagens)", $medCpp3, $medHphl3, $(if ($medCs3 -ne "N/A") { "{0:N1}" -f $medCs3 } else { "N/A" }), $(if ($medJava3 -ne "N/A") { "{0:N1}" -f $medJava3 } else { "N/A" }))

# Single-core reference
Write-Host ""
Write-Host "  Referencia single-core (ultimo run):" -ForegroundColor DarkGray
Write-Host "    05_mandelbrot:  C++ ~303 ms | HP-HL ~356 ms | C# ~443 ms | Java ~438 ms"
Write-Host "    03_raytracer:   C++ ~26 ms  | HP-HL ~78 ms  | C# ~143 ms | Java ~209 ms"

Write-Host ""
Write-Host "========================================================================" -ForegroundColor Cyan
Write-Host "   COMPARACAO DE SINTAXE" -ForegroundColor Cyan
Write-Host "========================================================================" -ForegroundColor Cyan
Write-Host ""
Write-Host "  HP-HL:" -ForegroundColor Green
Write-Host "    parallel foreach (var y in rows) {"
Write-Host "        ComputeRow(y);"
Write-Host "    }"
Write-Host ""
Write-Host "  C++ (OpenMP):" -ForegroundColor Blue
Write-Host "    #pragma omp parallel for reduction(+:total) schedule(dynamic, 1)"
Write-Host "    for (int y = 0; y < height; y++) {"
Write-Host "        total += ComputeRow(y);"
Write-Host "    }"
Write-Host ""
Write-Host "  C# (Parallel.For):" -ForegroundColor Magenta
Write-Host "    Parallel.For(0, height, () => 0L, (y, state, local) => {"
Write-Host "        return local + ComputeRow(y);"
Write-Host "    }, local => Interlocked.Add(ref total, local));"
Write-Host ""
Write-Host "  Java (Parallel Streams):" -ForegroundColor DarkYellow
Write-Host "    long total = IntStream.range(0, height).parallel()"
Write-Host "        .mapToLong(y -> ComputeRow(y)).sum();"
Write-Host ""
Write-Host "========================================================================" -ForegroundColor Cyan
