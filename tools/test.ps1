#!/usr/bin/env powershell
# tools/test.ps1 — Runs the HP-HL test suite
# Usage: powershell -File tools/test.ps1 [-Suite positive|negative|all|ci|selfhost|x64|llvm|ir|aarch64|wasm]
# Default: all

param(
    [ValidateSet("positive", "negative", "all", "ci", "parity", "stress", "backends", "selfhost", "x64", "llvm", "ir", "aarch64", "wasm", "debug", "lsp", "dap")]
    [string]$Suite = "all",
    [switch]$Verbose,
    [switch]$Help
)

$ErrorActionPreference = "Continue"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RootDir = (Resolve-Path (Join-Path $ScriptDir "..")).Path
# Multiplataforma: no Windows o build.ps1 produce `hphlc.exe`; no Unix/macOS o
# build.sh produz `hphlc` (sem extensao). Antes isto era hardcoded para
# Windows, e por isso o job Unix do CI so rodava `hello.hphl` na mao — o gate
# rodava em 1 dos 3 SOs.
$OnWindows = if ($null -ne (Get-Variable -Name IsWindows -ErrorAction SilentlyContinue)) {
    [bool]$IsWindows
} else {
    $true   # Windows PowerShell 5.1 nao tem $IsWindows
}
$CompilerName = if ($OnWindows) { "hphlc.exe" } else { "hphlc" }
$CompilerExe = Join-Path (Join-Path (Join-Path $RootDir "compiler") "bin") $CompilerName
# Executavel gerado: `.exe` no Windows, sem extensao no Unix/macOS.
$ExeSuffix = if ($OnWindows) { ".exe" } else { "" }
$TestsDir = Join-Path $RootDir "tests"

if ($Help) {
    Write-Host @"
HP-HL Test Runner
Usage: powershell -File tools/test.ps1 [options]

Options:
  -Suite <name>     Test suite to run: positive, negative, all, ci, backends, selfhost, x64, llvm, ir, aarch64, wasm, debug, lsp, dap (default: all)
  -Verbose          Verbose output
  -Help             Show this help
"@
    exit 0
}

if (-not (Test-Path $CompilerExe)) {
    Write-Host "ERROR: Compiler not found at $CompilerExe" -ForegroundColor Red
    Write-Host "Run 'powershell -File tools/build.ps1' first." -ForegroundColor Yellow
    exit 1
}

$pass = 0
$fail = 0
$skipped = 0
$failures = @()

# M32: executa um processo com TIMEOUT real e captura stdout+stderr.
# O comentario do Run-Test prometia timeout por teste, mas `& $exe` nao tem
# limite: um programa que trava (ex.: a corrida de GC do threads.hphl no LLVM)
# segurava a suite inteira. Usa System.Diagnostics.Process direto porque
# Start-Process -PassThru no PowerShell 5 nao popula ExitCode.
function Invoke-Capture {
    param(
        [string]$FilePath,
        [string[]]$Arguments = @(),
        [int]$TimeoutMs = 60000
    )
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $FilePath
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $quoted = @()
    foreach ($a in $Arguments) {
        if ($a -match '[\s"]') {
            $quoted += '"' + ($a -replace '"', '\"') + '"'
        } else {
            $quoted += $a
        }
    }
    $psi.Arguments = ($quoted -join ' ')
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    try {
        $null = $p.Start()
        $outTask = $p.StandardOutput.ReadToEndAsync()
        $errTask = $p.StandardError.ReadToEndAsync()
        if (-not $p.WaitForExit($TimeoutMs)) {
            try { $p.Kill() } catch { }
            $null = $p.WaitForExit(5000)
            return @{ ExitCode = -1; TimedOut = $true; Output = "" }
        }
        $text = ""
        try { $text = $outTask.Result + $errTask.Result } catch { }
        return @{ ExitCode = $p.ExitCode; TimedOut = $false; Output = $text }
    } catch {
        return @{ ExitCode = -1; TimedOut = $false; Output = $_.Exception.Message }
    } finally {
        $p.Dispose()
    }
}

function Run-Test {
    param(
        [string]$File,
        [string]$Expected = "ok",
        [string]$Backend = "x64"
    )

    # Determine expected outcome based on test directory
    # Tests in negative/ should expect error, positive/ should expect ok
    $testDir = Split-Path (Split-Path $File -Parent) -Leaf
    if ($testDir -eq "negative") {
        $Expected = "error"
    }

    $name = [System.IO.Path]::GetFileNameWithoutExtension($File)
    $baseName = [System.IO.Path]::GetFileName($File)
    $exeBase = if ($name) { $name } else { [System.IO.Path]::GetFileNameWithoutExtension($baseName) }

    if ($Verbose) {
        Write-Host "[run] $baseName" -ForegroundColor Gray
    }

    # M30 v0.89.0: detecção de imports (single-file vs project).
    # Tests em tests/positive com `import "X.hphl"` ou `import Mod;` exigem
    # resolução de imports; single-file falha. Criamos um .hphproj
    # temporário no cwd (_out) para que paths relativos da ImportLoader
    # (cwd-relative) funcionem, e usamos paths relativos ao cwd do projeto.
    $src = Get-Content $File -Raw
    $needsProject = ($src -match '^\s*import\s+"') -or ($src -match '^\s*import\s+\w')

    $compilerArgs = @()
    $tempProj = $null
    $prevCwd = $null
    if ($needsProject) {
        # Garante _out e cd nele (cwd do projeto; sources relativos partem
        # do cwd, então "../positive/foo.hphl" funciona e a ImportLoader
        # encontra "ModCore.hphl" via tests/positive/ModCore.hphl relativo).
        $outDir = Join-Path $TestsDir "_out"
        New-Item -ItemType Directory -Force -Path $outDir | Out-Null
        $tempProj = Join-Path $outDir ("$name.hpproj")
        # Path relativo ao projeto (cwd = outDir). Precisa apontar para o
        # arquivo real do teste: antes era fixo em ../positive, entao um
        # negativo com import nem chegava a ser lido (falhava por path).
        $testDirName = Split-Path (Split-Path $File -Parent) -Leaf
        $fileRel = "..\$testDirName\$baseName" -replace '\\','/'
        # JSON sem BOM (PowerShell Set-Content -Encoding UTF8 adiciona BOM que
        # o parser do hphlc não aceita). Usamos File.WriteAllText com UTF8NoBom.
        $projJson = '{"entry_task":"main","output":"_out/' + $name + '.exe","tasks":{"main":{"sources":["' + $fileRel + '"]}}}'
        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($tempProj, $projJson, $utf8NoBom)
        $prevCwd = Get-Location
        Set-Location $outDir
        $compilerArgs = @("--project", $name + ".hpproj")
    } else {
        $outExt = switch ($Backend) {
            "ir"      { ".ll" }
            "aarch64" { ".cross.o" }
            "wasm"    { ".wasm" }
            default   { $ExeSuffix }
        }
        $compilerArgs = @($File, "-o", "$TestsDir\_out\$name$outExt")
    }
    if ($src -match '(?m)^\s*//\s*@no-link\b') {
        $compilerArgs += "--no-link"
    }
    switch ($Backend) {
        "llvm"    { $compilerArgs += @("--backend", "llvm") }
        "ir"      { $compilerArgs += @("--backend", "ir", "--no-link") }
        "aarch64" { $compilerArgs += @("--backend", "llvm", "--target", "aarch64-linux-gnu") }
        "wasm"    { $compilerArgs += @("--backend", "llvm", "--target", "wasm32-unknown-unknown") }
    }

    $compileRes = Invoke-Capture -FilePath $CompilerExe -Arguments $compilerArgs -TimeoutMs 180000
    $output = $compileRes.Output
    $exitCode = $compileRes.ExitCode
    if ($compileRes.TimedOut) { $output = "TIMEOUT na compilacao (180s). " + $output }

    if ($prevCwd) { Set-Location $prevCwd }

    if ($tempProj -and (Test-Path $tempProj)) { Remove-Item $tempProj -ErrorAction SilentlyContinue }

    # M32: testes positivos EXECUTAM o binario gerado.
    #
    # Antes o harness so verificava o exit code do COMPILADOR, entao um
    # programa que compilava mas quebrava em runtime contava como passou.
    # Foi assim que o bug do `%` (que corrompia registradores no x64) e o
    # free indevido de list que escapava entraram no HPHL sem ninguem
    # perceber: a suite inteira verde nas duas occasionais. Compilar nao e
    # correctness, e a suite precisa dizer a verdade sobre runtime.
    #
    # Regras:
    #  - so para `Expected = ok` e para backends que produzem executavel
    #    (ir/aarch64/wasm nao rodam aqui);
    #  - timeout por teste, para o suite nao travar num loop infinito;
    #  - `// @no-run` no topo desliga a execucao, para quem precisa de GPU,
    #    rede ou stdin;
    #  - a saida do binario vai para o relatorio de falha, porque sem ela o
    #    unico sintoma e "exit=1".
    $runNote = ""
    # Executa o binario nos backends que produzem executavel rodavel:
    #   x64  -> .exe nativo
    #   llvm -> .exe linkado (mesmo caminho de codegen do IR)
    # Nao executa em `ir` (--no-link, so .ll), `aarch64` (.cross.o) nem
    # `wasm` (.wasm, precisa de um runner JS): nesses casos so da para
    # verificar que o compilador nao quebrou.
    #
    # Antes isto era `Backend -eq "x64"` apenas. O backend LLVM -- que e o
    # backend do engine -- nunca teve um programa EXECUTADO pela suite:
    # "compilou" contava como passou. Foi assim que o overflow de heap da
    # celula de enum rico (irgen.cpp: malloc(i64 16) fixo com 3 payloads)
    # sobreviveu. Ver tests/positive/enum_rich_regress.hphl.
    $runnable = ($Backend -eq "x64" -or $Backend -eq "llvm")
    $noRun = ($src -match '(?m)^\s*//\s*@no-run\b') -or ($src -match '(?m)^\s*//\s*@no-link\b')
    if ($Expected -eq "ok" -and $exitCode -eq 0 -and $runnable -and -not $noRun) {
        $exe = [System.IO.Path]::Combine($TestsDir, "_out", "$name$ExeSuffix")
        if (Test-Path $exe) {
            $prev = Get-Location
            Set-Location (Join-Path $TestsDir "_out")
            try {
                $runRes = Invoke-Capture -FilePath $exe -Arguments @() -TimeoutMs 60000
                $runOut = $runRes.Output
                $runExit = $runRes.ExitCode
                if ($runRes.TimedOut) { $runOut = "TIMEOUT depois de 60s. " + $runOut }
            } catch {
                $runOut = $_.Exception.Message
                $runExit = 1
            } finally {
                Set-Location $prev
            }
            if ($runExit -ne 0) {
                $exitCode = $runExit
                $runNote = "runtime exit=$runExit" + (($runOut -replace '\s+', ' ').Trim())
            }
        } else {
            $runNote = "binario nao encontrado para executar"
        }
    }

    # M30 v0.89.0: testes negativos que devem panic em runtime
    # (ex.: bounds check, assert, divisão por zero) saem com exit 1
    # APÓS executar. O compilador retorna 0, mas a execução falha.
    # Executamos o binário gerado para validar o exit code real.
    if ($Expected -eq "error" -and $exitCode -eq 0) {
        $exe = [System.IO.Path]::Combine($TestsDir, "_out", "$name$ExeSuffix")
        if (Test-Path $exe) {
            $negRes = Invoke-Capture -FilePath $exe -Arguments @() -TimeoutMs 60000
            $exitCode = $negRes.ExitCode
            Remove-Item $exe -ErrorAction SilentlyContinue
            Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name.tmp.s")) -ErrorAction SilentlyContinue
            Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name.tmp.o")) -ErrorAction SilentlyContinue
        }
    }

    $success = $false
    switch ($Expected) {
        "ok" { $success = ($exitCode -eq 0) }
        "error" { $success = ($exitCode -ne 0) }
    }

    # Clean up generated artifacts
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name$ExeSuffix")) -ErrorAction SilentlyContinue
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name*.tmp.s")) -ErrorAction SilentlyContinue
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name*.tmp.o")) -ErrorAction SilentlyContinue
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name.ll")) -ErrorAction SilentlyContinue
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name*.cross.o")) -ErrorAction SilentlyContinue
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "$name.wasm")) -ErrorAction SilentlyContinue
    Remove-Item "crash.log" -ErrorAction SilentlyContinue
    Remove-Item "crash.dmp" -ErrorAction SilentlyContinue
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "crash.log")) -ErrorAction SilentlyContinue
    Remove-Item ([System.IO.Path]::Combine($TestsDir, "_out", "crash.dmp")) -ErrorAction SilentlyContinue

    if ($success) {
        $script:pass++
        if ($Verbose) {
            Write-Host "[PASS] $baseName" -ForegroundColor Green
        }
    } else {
        $script:fail++
        $script:failures += $baseName
        Write-Host "[FAIL] $baseName (exit=$exitCode, expected=$Expected) $runNote" -ForegroundColor Red
    }
}

function Run-Positive {
    $dir = Join-Path $TestsDir "positive"
    if (-not (Test-Path $dir)) {
        Write-Host "SKIP: positive/ not found" -ForegroundColor Yellow
        return
    }
    Get-ChildItem -Path $dir -Filter "*.hphl" | Where-Object { $_.Name -notlike "Mod*.hphl" } | ForEach-Object {
        Run-Test -File $_.FullName -Expected "ok"
    }
}

function Run-Negative {
    $dir = Join-Path $TestsDir "negative"
    if (-not (Test-Path $dir)) {
        Write-Host "SKIP: negative/ not found" -ForegroundColor Yellow
        return
    }
    $files = Get-ChildItem -Path $dir -Filter "*.hphl"
    foreach ($file in $files) {
        $expected = "error"
        Run-Test -File $file.FullName -Expected $expected
    }
}

function Run-Selfhost {
    # Os testes do selfhost moram em <root>/selfhost/, NÃO em tests/selfhost/
    # (que nunca existiu). A suite procurava o path errado, imprimia "SKIP"
    # e seguia — um no-op silencioso que fazia o CI verde sem rodar nada.
    #
    # Só `tst_*.hphl` e `demo.hphl` são programas autônomos: `main.hphl` é o
    # compilador amalgamado e `src/` são módulos (importam uns aos outros).
    $dir = Join-Path $RootDir "selfhost"
    if (-not (Test-Path $dir)) {
        Write-Host "SKIP: selfhost/ not found (no selfhost tests)" -ForegroundColor Yellow
        return
    }
    $files = @(Get-ChildItem -Path $dir -Filter "tst_*.hphl")
    $demo = Join-Path $dir "demo.hphl"
    if (Test-Path $demo) { $files += Get-Item $demo }
    if ($files.Count -eq 0) {
        Write-Host "SKIP: no tst_*.hphl in selfhost/" -ForegroundColor Yellow
        return
    }
    foreach ($f in $files) {
        Run-Test -File $f.FullName -Expected "ok"
    }
}

function Run-Backend {
    param([string]$Name)
    $dir = Join-Path $TestsDir $Name
    $files = @()
    if (Test-Path $dir) {
        $files = @(Get-ChildItem -Path $dir -Filter "*.hphl")
    }
    if ($files.Count -eq 0) {
        $posDir = Join-Path $TestsDir "positive"
        if (Test-Path $posDir) {
            $files = @(Get-ChildItem -Path $posDir -Filter "*.hphl" | Where-Object { $_.Name -notlike "Mod*.hphl" })
        }
    }
    if ($files.Count -eq 0) {
        Write-Host "SKIP: No tests found for backend $Name" -ForegroundColor Yellow
        return
    }
    Write-Host "Running backend '$Name' across $($files.Count) tests..." -ForegroundColor Cyan
    foreach ($f in $files) {
        Run-Test -File $f.FullName -Expected "ok" -Backend $Name
    }
}

New-Item -ItemType Directory -Force -Path "$TestsDir\_out" | Out-Null

$cProbeSrc = Join-Path $RootDir "tests\native_abi\c_probe.c"
if (Test-Path $cProbeSrc) {
    $gccExe = "C:\msys64\ucrt64\bin\gcc.exe"
    if (-not (Test-Path $gccExe)) { $gccExe = "gcc" }
    $probeOutDir = Join-Path $TestsDir "_out"
    $probeAbiDir = Join-Path $RootDir "tests\native_abi"
    $probeDll = Join-Path $probeAbiDir "c_probe.dll"
    if (-not (Test-Path $probeDll)) {
        & $gccExe -shared -o (Join-Path $probeAbiDir "libc_probe.dll") "-Wl,--out-implib,$probeAbiDir\libc_probe.a" $cProbeSrc
        Copy-Item (Join-Path $probeAbiDir "libc_probe.dll") $probeDll -Force -ErrorAction SilentlyContinue
    }
    Copy-Item $probeDll $probeOutDir -Force -ErrorAction SilentlyContinue
    Copy-Item (Join-Path $probeAbiDir "libc_probe.dll") $probeOutDir -Force -ErrorAction SilentlyContinue
    Copy-Item (Join-Path $probeAbiDir "libc_probe.a") $probeOutDir -Force -ErrorAction SilentlyContinue

    $sampleApiSrc = Join-Path $RootDir "tests\bindgen\sample_c_api.c"
    if (Test-Path $sampleApiSrc) {
        $sampleAbiDir = Join-Path $RootDir "tests\bindgen"
        $sampleDll = Join-Path $sampleAbiDir "my_graphics.dll"
        if (-not (Test-Path $sampleDll)) {
            & $gccExe -shared -o (Join-Path $sampleAbiDir "libmy_graphics.dll") "-Wl,--out-implib,$sampleAbiDir\libmy_graphics.a" $sampleApiSrc
            Copy-Item (Join-Path $sampleAbiDir "libmy_graphics.dll") $sampleDll -Force -ErrorAction SilentlyContinue
        }
        Copy-Item $sampleDll $probeOutDir -Force -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $sampleAbiDir "libmy_graphics.dll") $probeOutDir -Force -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $sampleAbiDir "libmy_graphics.a") $probeOutDir -Force -ErrorAction SilentlyContinue
    }
    if (-not $env:HPHL_LIBDIR) {
        $env:HPHL_LIBDIR = "$probeAbiDir;$probeOutDir"
    } elseif ($env:HPHL_LIBDIR -notmatch "native_abi") {
        $env:HPHL_LIBDIR = "$probeAbiDir;$probeOutDir;$env:HPHL_LIBDIR"
    }
}

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "HP-HL Test Suite: $Suite" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan
Write-Host ""

switch ($Suite) {
    "positive"  { Run-Positive }
    "negative"  { Run-Negative }
    "selfhost"  { Run-Selfhost }
    "x64"       { Run-Backend "x64" }
    "llvm"      { Run-Backend "llvm" }
    "ir"        { Run-Backend "ir" }
    "aarch64"   { Run-Backend "aarch64" }
    "wasm"      { Run-Backend "wasm" }
    "backends" {
        Run-Backend "x64"
        Run-Backend "llvm"
        Run-Backend "ir"
        Run-Backend "aarch64"
        Run-Backend "wasm"
    }
    "all" {
        Run-Positive
        Run-Negative
        Run-Selfhost
    }
    # O que o CI tem que rodar. `all` NAO inclua backends (5x o tempo, e
    # localmente ninguem quer), mas o CI precisa: o backend LLVM/IR e o do
    # engine, e era nele que viviam os bugs de enum rico. `all` tambem nao
    # checa os executaveis dos backends que produzem .exe.
    "parity"    {
        $parityScript = Join-Path $ScriptDir "check_backend_parity.ps1"
        if (Test-Path $parityScript) {
            & powershell -NoProfile -ExecutionPolicy Bypass -File $parityScript
            if ($LASTEXITCODE -eq 0) { $pass++ } else { $fail++; $failures += "check_backend_parity.ps1" }
        }
    }
    "stress"    {
        $stressDir = Join-Path $TestsDir "stress"
        if (Test-Path $stressDir) {
            Get-ChildItem -Path $stressDir -Filter "*.hphl" | ForEach-Object {
                Run-Test -File $_.FullName -Expected "ok" -Backend "x64"
                Run-Test -File $_.FullName -Expected "ok" -Backend "llvm"
            }
        } else {
            Write-Host "SKIP: tests/stress/ not found" -ForegroundColor Yellow
        }
    }
    "ci" {
        $parityScript = Join-Path $ScriptDir "check_backend_parity.ps1"
        if (Test-Path $parityScript) {
            & powershell -NoProfile -ExecutionPolicy Bypass -File $parityScript
            if ($LASTEXITCODE -eq 0) { $pass++ } else { $fail++; $failures += "check_backend_parity.ps1" }
        }
        Run-Positive
        Run-Negative
        Run-Selfhost
        Run-Backend "x64"
        Run-Backend "llvm"
        Run-Backend "ir"
        Run-Backend "aarch64"
        Run-Backend "wasm"
    }
    default { Write-Host "Unknown suite: $Suite" -ForegroundColor Red; exit 1 }
}

Write-Host ""
Write-Host "========================================" -ForegroundColor Cyan
Write-Host "Results: $($pass) passed, $($fail) failed" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan

if ($fail -gt 0) {
    Write-Host ""
    Write-Host "Failures:" -ForegroundColor Red
    $failures | ForEach-Object { Write-Host "  - $_" -ForegroundColor Red }
    exit 1
}

exit 0
