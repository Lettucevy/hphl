# ==============================================================================
# install_packages.ps1 - Baixa / atualiza os pacotes oficiais HP-HL do GitHub
# Repositorio: https://github.com/Lettucevy/hphl (pasta packages/)
# ==============================================================================
param(
    [string]$TargetDir = "",
    [string]$Repo = "Lettucevy/hphl",
    [string]$Branch = "main",
    [string[]]$Packages = @()
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($TargetDir)) {
    if ($env:HPHL_HOME) {
        $TargetDir = Join-Path $env:HPHL_HOME "packages"
    } else {
        $TargetDir = "C:\HPHL\packages"
    }
}

if (-not (Test-Path $TargetDir)) {
    New-Item -ItemType Directory -Path $TargetDir -Force | Out-Null
}

Write-Host "==> Baixando pacotes oficiais HP-HL de https://github.com/$Repo ($Branch)..." -ForegroundColor Cyan
Write-Host "    Destino: $TargetDir" -ForegroundColor Gray

$tmpRoot = Join-Path $env:TEMP ("hphl_pkgs_" + [Guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory -Path $tmpRoot -Force | Out-Null

try {
    $zipPath = Join-Path $tmpRoot "repo.zip"
    $zipUrl = "https://github.com/$Repo/archive/refs/heads/$Branch.zip"

    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Write-Host "--> Baixando arquivo ZIP do GitHub..." -ForegroundColor Yellow
    Invoke-WebRequest -Uri $zipUrl -OutFile $zipPath -UseBasicParsing

    Write-Host "--> Extraindo pasta packages/..." -ForegroundColor Yellow
    $extractDir = Join-Path $tmpRoot "extracted"
    Expand-Archive -Path $zipPath -DestinationPath $extractDir -Force

    $repoDir = Get-ChildItem -Path $extractDir -Directory | Select-Object -First 1
    if (-not $repoDir) {
        throw "Estrutura inesperada no ZIP baixado do GitHub."
    }
    $srcPackages = Join-Path $repoDir.FullName "packages"
    if (-not (Test-Path $srcPackages)) {
        throw "Pasta 'packages/' nao encontrada no repositorio $Repo."
    }

    if ($Packages.Count -gt 0) {
        foreach ($pkg in $Packages) {
            $pSrc = Join-Path $srcPackages $pkg
            if (Test-Path $pSrc) {
                Copy-Item -Path $pSrc -Destination $TargetDir -Recurse -Force
                Write-Host "  [OK] Pacote '$pkg' instalado." -ForegroundColor Green
            } else {
                Write-Host "  [AVISO] Pacote '$pkg' nao encontrado no repositorio." -ForegroundColor Yellow
            }
        }
    } else {
        Get-ChildItem -Path $srcPackages | ForEach-Object {
            Copy-Item -Path $_.FullName -Destination $TargetDir -Recurse -Force
        }
        Write-Host "==> Todos os pacotes oficiais foram sincronizados em $TargetDir!" -ForegroundColor Green
    }
} finally {
    if (Test-Path $tmpRoot) {
        Remove-Item -Path $tmpRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}
