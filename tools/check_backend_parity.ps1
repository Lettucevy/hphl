#!/usr/bin/env powershell
# tools/check_backend_parity.ps1 — GATE-001: Automatic Backend Case Parity Checker
# Verifies that x64 (expr_hir.cpp / match_pattern.cpp) and LLVM (irgen.cpp)
# handle the exact same set of HIR / Pattern / SBType cases defined in headers.

$ErrorActionPreference = "Stop"
$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RootDir = (Resolve-Path (Join-Path $ScriptDir "..")).Path
$SrcDir = Join-Path $RootDir "compiler\src"

$hirH      = Join-Path $SrcDir "hir\hir.h"
$hirCpp    = Join-Path $SrcDir "hir\hir.cpp"
$astH      = Join-Path $SrcDir "ast\ast.h"
$sbH       = Join-Path $SrcDir "stdlib\stdbuiltins.h"
$irgenCpp  = Join-Path $SrcDir "irgen\irgen.cpp"
$x64HirCpp = Join-Path $SrcDir "codegen\expr_hir.cpp"
$x64PatCpp = Join-Path $SrcDir "codegen\match_pattern.cpp"

function Get-EnumValues {
    param([string]$File, [string]$EnumName)
    $raw = Get-Content $File -Raw
    $raw = [regex]::Replace($raw, '//[^\r\n]*', '')
    $raw = [regex]::Replace($raw, '/\*[\s\S]*?\*/', '')
    $pattern = "enum\s+class\s+$([regex]::Escape($EnumName))\s*\{([\s\S]*?)\};"
    $m = [regex]::Match($raw, $pattern)
    if (-not $m.Success) {
        throw "Enum '$EnumName' not found in $File"
    }
    $vals = @()
    foreach ($part in ($m.Groups[1].Value -split ',')) {
        $tok = ($part -replace '=.*', '').Trim()
        if ($tok -match '^[A-Za-z_]\w*$') {
            $vals += $tok
        }
    }
    return ($vals | Sort-Object -Unique)
}

function Get-SwitchCases {
    param([string]$File, [string]$Prefix)
    $matches = Select-String -Path $File -Pattern "case\s+$([regex]::Escape($Prefix))::(\w+)" -AllMatches
    $vals = @()
    foreach ($line in $matches) {
        foreach ($m in $line.Matches) {
            $vals += $m.Groups[1].Value
        }
    }
    return ($vals | Sort-Object -Unique)
}

$errors = 0

function Assert-Parity {
    param(
        [string]$Label,
        [string[]]$Declared,
        [string[]]$SetA,
        [string]$NameA,
        [string[]]$SetB,
        [string]$NameB,
        [string[]]$AllowMissingA = @(),
        [string[]]$AllowMissingB = @()
    )
    $missA = @($Declared | Where-Object { $SetA -notcontains $_ -and $AllowMissingA -notcontains $_ })
    $missB = @($Declared | Where-Object { $SetB -notcontains $_ -and $AllowMissingB -notcontains $_ })
    $onlyA = @($SetA | Where-Object { $SetB -notcontains $_ -and $AllowMissingB -notcontains $_ })
    $onlyB = @($SetB | Where-Object { $SetA -notcontains $_ -and $AllowMissingA -notcontains $_ })

    if ($missA.Count -eq 0 -and $missB.Count -eq 0 -and $onlyA.Count -eq 0 -and $onlyB.Count -eq 0) {
        Write-Host "[PASS] $Label ($($Declared.Count) cases: $NameA == $NameB)" -ForegroundColor Green
    } else {
        $script:errors++
        Write-Host "[FAIL] $Label parity mismatch!" -ForegroundColor Red
        if ($missA.Count -gt 0) { Write-Host "  Missing in ${NameA}: $($missA -join ', ')" -ForegroundColor Red }
        if ($missB.Count -gt 0) { Write-Host "  Missing in ${NameB}: $($missB -join ', ')" -ForegroundColor Red }
        if ($onlyA.Count -gt 0) { Write-Host "  In $NameA only: $($onlyA -join ', ')" -ForegroundColor Yellow }
        if ($onlyB.Count -gt 0) { Write-Host "  In $NameB only: $($onlyB -join ', ')" -ForegroundColor Yellow }
    }
}

Write-Host "=== GATE-001: Backend Case Parity Check ===" -ForegroundColor Cyan

$declCall = Get-EnumValues $hirH "HirCallKind"
$irCall   = Get-SwitchCases $irgenCpp "HirCallKind"
$x64Call  = Get-SwitchCases $x64HirCpp "HirCallKind"
Assert-Parity -Label "HirCallKind" -Declared $declCall -SetA $irCall -NameA "irgen.cpp" -SetB $x64Call -NameB "expr_hir.cpp"

$declExpr = Get-EnumValues $hirH "HirExprKind"
$irExpr   = Get-SwitchCases $irgenCpp "HirExprKind"
$x64Expr  = Get-SwitchCases $x64HirCpp "HirExprKind"
Assert-Parity -Label "HirExprKind" -Declared $declExpr -SetA $irExpr -NameA "irgen.cpp" -SetB $x64Expr -NameB "expr_hir.cpp"

$declStmt = Get-EnumValues $hirH "HirStmtKind"
$irStmt   = Get-SwitchCases $irgenCpp "HirStmtKind"
$x64Stmt  = Get-SwitchCases $x64HirCpp "HirStmtKind"
Assert-Parity -Label "HirStmtKind" -Declared $declStmt -SetA $irStmt -NameA "irgen.cpp" -SetB $x64Stmt -NameB "expr_hir.cpp"

$declPat  = Get-EnumValues $astH "K"
$hirPat   = Get-SwitchCases $hirCpp "Pattern::K"
$x64Pat   = Get-SwitchCases $x64PatCpp "Pattern::K"
Assert-Parity -Label "Pattern::K" -Declared $declPat -SetA $hirPat -NameA "hir.cpp" -SetB $x64Pat -NameB "match_pattern.cpp"

$declSB   = Get-EnumValues $sbH "SBType"
$irSB     = Get-SwitchCases $irgenCpp "SBType"
# Verify every SBType appears in irgen.cpp (for both params and return)
$missSB   = @($declSB | Where-Object { $irSB -notcontains $_ })
if ($missSB.Count -eq 0) {
    Write-Host "[PASS] SBType ($($declSB.Count) types handled in irgen.cpp)" -ForegroundColor Green
} else {
    $errors++
    Write-Host "[FAIL] SBType missing in irgen.cpp: $($missSB -join ', ')" -ForegroundColor Red
}

if ($errors -gt 0) {
    Write-Host "Parity check FAILED with $errors mismatch(es)." -ForegroundColor Red
    exit 1
}
Write-Host "All backend parity checks PASSED." -ForegroundColor Green
exit 0
