[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string[]]$Packages,

    [string]$MsysRoot = 'C:/msys64',

    [int]$MaxAttempts = 4
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$pacman = Join-Path $MsysRoot 'usr/bin/pacman.exe'
$syncDir = Join-Path $MsysRoot 'var/lib/pacman/sync'

if (!(Test-Path -LiteralPath $pacman -PathType Leaf)) {
    throw "MSYS2 pacman was not found: $pacman"
}

function Clear-PacmanSyncDb {
    if (Test-Path -LiteralPath $syncDir -PathType Container) {
        Get-ChildItem -LiteralPath $syncDir -Force -ErrorAction SilentlyContinue |
            Remove-Item -Force -Recurse -ErrorAction SilentlyContinue
    }
}

for ($attempt = 1; $attempt -le $MaxAttempts; $attempt++) {
    $syncFlag = if ($attempt -eq 1) { '-Syu' } else { '-Syyu' }
    & $pacman $syncFlag --noconfirm --disable-download-timeout
    if ($LASTEXITCODE -eq 0) {
        break
    }
    if ($attempt -eq $MaxAttempts) {
        throw "pacman $syncFlag failed after $MaxAttempts attempts (exit $LASTEXITCODE)."
    }
    Write-Warning "pacman $syncFlag attempt $attempt failed (exit $LASTEXITCODE); clearing sync databases and retrying..."
    Clear-PacmanSyncDb
    Start-Sleep -Seconds ($attempt * 5)
}

for ($attempt = 1; $attempt -le $MaxAttempts; $attempt++) {
    $pacmanArgs = if ($attempt -eq 1) {
        @('-S', '--noconfirm', '--needed', '--disable-download-timeout') + $Packages
    } else {
        @('-Syyu', '--noconfirm', '--needed', '--disable-download-timeout') + $Packages
    }
    & $pacman @pacmanArgs
    if ($LASTEXITCODE -eq 0) {
        break
    }
    if ($attempt -eq $MaxAttempts) {
        throw "pacman package install failed after $MaxAttempts attempts (exit $LASTEXITCODE)."
    }
    Write-Warning "pacman package install attempt $attempt failed (exit $LASTEXITCODE); clearing sync databases and retrying..."
    Clear-PacmanSyncDb
    Start-Sleep -Seconds ($attempt * 5)
}
