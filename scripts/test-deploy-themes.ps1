[CmdletBinding()]
param(
    [string]$SkinLoaderTest = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$entry = Join-Path $PSScriptRoot 'deploy-themes.ps1'
$source = Join-Path $root 'themes/fcitx5-theme-collection'
$temporary = Join-Path $root "build/deploy-themes-test-$([guid]::NewGuid().ToString('N'))"
$prefix = Join-Path $temporary 'prefix'

function Assert-Failure([scriptblock]$Action, [string]$Message) {
    $failure = $null
    try { & $Action | Out-Null } catch { $failure = $_.Exception.Message }
    if (!$failure -or $failure -notlike "*$Message*") {
        throw "Expected failure containing '$Message', got '$failure'."
    }
}

try {
    $tokens = $null
    $parseErrors = $null
    [void][Management.Automation.Language.Parser]::ParseFile($entry, [ref]$tokens, [ref]$parseErrors)
    if ($parseErrors.Count) { throw "Parse error in $entry" }

    Assert-Failure { & $entry -Prefix $prefix -Source (Join-Path $temporary 'missing-collection') } 'not initialized or missing theme/'

    & $entry -Prefix $prefix -Source $source -WhatIf
    if (Test-Path -LiteralPath $prefix) {
        throw 'WhatIf created deployment directories.'
    }

    # Seed base built-in skins and ensure full theme deployment preserves them.
    $baseSkinDir = Join-Path $prefix 'share/fcitx5/skins'
    New-Item -ItemType Directory -Force $baseSkinDir | Out-Null
    foreach ($baseSkin in @('macos-default.conf', 'win11-fluent.conf', 'black-gold.conf')) {
        Copy-Item -LiteralPath (Join-Path $root "win32/skins/$baseSkin") -Destination (Join-Path $baseSkinDir $baseSkin) -Force
    }

    & $entry -Prefix $prefix -Source $source | Out-Null

    $expectedCollection = @(
        'Ink.conf',
        'Matcha.conf',
        'Morandi.conf',
        'Tiffany.conf',
        'Twilight.conf',
        'blibli.conf',
        'naive.conf',
        'nordic.conf',
        'sky.conf',
        'wetype.conf'
    )
    $excludedDuplicates = @('BlackGold.conf', 'win11.conf')

    $deployedSkins = @(Get-ChildItem -LiteralPath $baseSkinDir -Filter '*.conf' -File | Select-Object -ExpandProperty Name | Sort-Object)
    $expectedAll = @(@('macos-default.conf', 'win11-fluent.conf', 'black-gold.conf') + $expectedCollection | Sort-Object)
    if (($deployedSkins -join ',') -ne ($expectedAll -join ',')) {
        throw "Unexpected deployed skin set. Expected [$($expectedAll -join ', ')], got [$($deployedSkins -join ', ')]."
    }

    foreach ($name in $expectedCollection) {
        if ((Get-FileHash -LiteralPath (Join-Path $source "theme/$name")).Hash -ne
            (Get-FileHash -LiteralPath (Join-Path $baseSkinDir $name)).Hash) {
            throw "Deployed theme digest mismatch: $name"
        }
    }
    foreach ($dup in $excludedDuplicates) {
        if (Test-Path -LiteralPath (Join-Path $baseSkinDir $dup)) {
            throw "Duplicate theme should have been excluded: $dup"
        }
    }
    $singleThemes = @(Get-ChildItem -LiteralPath $baseSkinDir -Filter 'catppuccin-*.conf' -File)
    if ($singleThemes.Count) {
        throw 'Single-mode Catppuccin themes must not be deployed.'
    }

    foreach ($doc in @('LICENSE.md', 'README.md')) {
        $dst = Join-Path $prefix "licenses/fcitx5-theme-collection/$doc"
        if (!(Test-Path -LiteralPath $dst -PathType Leaf)) {
            throw "Missing deployed license/attribution file: $doc"
        }
        if ((Get-FileHash -LiteralPath (Join-Path $source $doc)).Hash -ne
            (Get-FileHash -LiteralPath $dst).Hash) {
            throw "License/attribution digest mismatch: $doc"
        }
    }

    if ($SkinLoaderTest) {
        if (!(Test-Path -LiteralPath $SkinLoaderTest -PathType Leaf)) {
            throw "SkinLoaderTest executable was not found: $SkinLoaderTest"
        }
        & $SkinLoaderTest --verify-builtin-dir $baseSkinDir
        if ($LASTEXITCODE -ne 0) {
            throw "SkinLoaderTest failed verifying deployed skins ($LASTEXITCODE)."
        }
    }

    Write-Output "PASS: deploy-themes.ps1 deploys 10 deduplicated dual-mode themes and licenses without duplicating base skins or copying theme-single."
} finally {
    $resolved = [IO.Path]::GetFullPath($temporary)
    if (!$resolved.StartsWith(($root + '\build\'), [StringComparison]::OrdinalIgnoreCase)) {
        throw "Unexpected cleanup path: $resolved"
    }
    if (Test-Path -LiteralPath $resolved) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
