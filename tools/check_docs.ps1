<#
.SYNOPSIS
    Valida links relativos, trechos de código com sintaxe não suportada e metadados de design na documentação do HP-HL.
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

function Get-ActiveDocFiles {
    $files = [System.Collections.Generic.List[System.IO.FileInfo]]::new()

    Get-ChildItem -Path $repoRoot -Filter '*.md' -File | ForEach-Object {
        $files.Add($_)
    }

    foreach ($dirName in @('docs', 'DOCSLOCAIS')) {
        $dirPath = Join-Path $repoRoot $dirName
        if (-not (Test-Path $dirPath)) { continue }

        Get-ChildItem -Path $dirPath -Filter '*.md' -File -Recurse | Where-Object {
            $_.FullName -notmatch '([\\/])DOCSLOCAIS\1archive\1'
        } | ForEach-Object {
            $files.Add($_)
        }
    }

    return $files | Sort-Object FullName
}

function Strip-CodeBlocksAndInlineCode {
    param([string]$Content)

    # Remove fenced code blocks (``` ... ```) preserving line count is not needed here since we only inspect links,
    # or replace lines inside fences so line numbers stay accurate.
    $lines = $Content -split "`r?`n"
    $out = [System.Collections.Generic.List[string]]::new($lines.Count)
    $inFence = $false

    foreach ($line in $lines) {
        if ($line -match '^\s*```') {
            $inFence = -not $inFence
            $out.Add('')
            continue
        }
        if ($inFence) {
            $out.Add('')
        }
        else {
            # Strip inline code spans `...` on the same line so code examples aren't treated as Markdown links.
            $cleaned = [regex]::Replace($line, '`[^`]*`', '')
            $out.Add($cleaned)
        }
    }

    return $out
}

function Resolve-MarkdownLinkTarget {
    param(
        [string]$RawTarget,
        [string]$SourceDir
    )

    $target = $RawTarget.Trim()
    # Handle optional title in [text](path "title")
    if ($target -match '^<([^>]+)>') {
        $target = $Matches[1]
    }
    elseif ($target -match '^(\S+)\s+["'']') {
        $target = $Matches[1]
    }

    if ([string]::IsNullOrWhiteSpace($target)) { return $null }
    if ($target -match '^(https?:|mailto:|file:|#)') { return $null }

    $pathPart = ($target -split '#', 2)[0]
    $pathPart = ($pathPart -split '\?', 2)[0]
    if ([string]::IsNullOrWhiteSpace($pathPart)) { return $null }

    $candidate = Join-Path $SourceDir $pathPart
    return $candidate
}

$errors = [System.Collections.Generic.List[string]]::new()
$activeFiles = Get-ActiveDocFiles

$linkRegex = [regex]'!?\[[^\]]*\]\(([^)]+)\)'
$bannedPatterns = @(
    @{ Name = 'try/finally block syntax'; Pattern = '\}\s*finally\s*\{' }
)

foreach ($file in $activeFiles) {
    $relPath = $file.FullName.Substring($repoRoot.Length + 1).Replace('\', '/')
    $content = [System.IO.File]::ReadAllText($file.FullName, [System.Text.Encoding]::UTF8)

    # Check (a): relative Markdown links outside fenced code blocks and inline code spans
    $proseLines = Strip-CodeBlocksAndInlineCode -Content $content
    for ($i = 0; $i -lt $proseLines.Count; $i++) {
        $line = $proseLines[$i]
        foreach ($m in $linkRegex.Matches($line)) {
            $rawTarget = $m.Groups[1].Value
            $resolved = Resolve-MarkdownLinkTarget -RawTarget $rawTarget -SourceDir $file.DirectoryName
            if ($null -ne $resolved -and -not (Test-Path -LiteralPath $resolved)) {
                $errors.Add("[LINK] $relPath`:$($i + 1) -> broken target '$rawTarget'")
            }
        }
    }

    # Check (b): banned unimplemented syntax inside fenced code blocks
    $lines = $content -split "`r?`n"
    $inFence = $false
    $fenceLang = ''
    $fenceStartLine = 0
    $fenceBuffer = [System.Text.StringBuilder]::new()

    for ($i = 0; $i -lt $lines.Count; $i++) {
        $line = $lines[$i]
        if ($line -match '^\s*```(.*)$') {
            if (-not $inFence) {
                $inFence = $true
                $fenceLang = $Matches[1].Trim().ToLowerInvariant()
                $fenceStartLine = $i + 1
                $null = $fenceBuffer.Clear()
            }
            else {
                $inFence = $false
                $blockText = $fenceBuffer.ToString()
                # Strip line and block comments so explanatory comments don't trigger code syntax checks
                $codeOnly = [regex]::Replace($blockText, '//[^\r\n]*', '')
                $codeOnly = [regex]::Replace($codeOnly, '/\*[\s\S]*?\*/', '')
                $isCodeTarget = ($fenceLang -eq '' -or $fenceLang -eq 'hphl' -or $fenceLang -eq 'hp-hl')
                if ($isCodeTarget -and $blockText -notmatch '(?i)N[ÃA]O COMPILA|NOT SUPPORTED') {
                    foreach ($bp in $bannedPatterns) {
                        if ($codeOnly -match $bp.Pattern) {
                            $errors.Add("[SYNTAX] $relPath`:$fenceStartLine -> fenced block contains banned $($bp.Name)")
                        }
                    }
                }
            }
            continue
        }

        if ($inFence) {
            $null = $fenceBuffer.AppendLine($line)
        }
    }
}

# Check (c): NativeABI design docs metadata headers
$nativeAbiDir = Join-Path $repoRoot 'DOCSLOCAIS\NativeABI'
$nativeAbiCount = 0
if (Test-Path $nativeAbiDir) {
    $nativeAbiFiles = Get-ChildItem -Path $nativeAbiDir -Filter '*.md' -File | Sort-Object Name
    foreach ($rf in $nativeAbiFiles) {
        $nativeAbiCount++
        $relPath = $rf.FullName.Substring($repoRoot.Length + 1).Replace('\', '/')
        $text = [System.IO.File]::ReadAllText($rf.FullName, [System.Text.Encoding]::UTF8)

        if ($text -notmatch '2026-11-13') {
            $errors.Add("[HEADER] $relPath -> missing modification date '2026-11-13'")
        }
        if ($text -notmatch '(?i)A implementar|a implementar|pendente') {
            $errors.Add("[HEADER] $relPath -> missing pending implementation status ('A implementar' / 'pendente')")
        }
    }
}
else {
    $errors.Add("[HEADER] Directory not found: DOCSLOCAIS/NativeABI")
}

Write-Host "Checked $($activeFiles.Count) active markdown files and $nativeAbiCount NativeABI docs."

if ($errors.Count -gt 0) {
    Write-Host "Found $($errors.Count) issue(s):" -ForegroundColor Red
    foreach ($err in $errors) {
        Write-Host "  $err" -ForegroundColor Red
    }
    exit 1
}

Write-Host "All documentation checks passed (0 issues)." -ForegroundColor Green
exit 0
