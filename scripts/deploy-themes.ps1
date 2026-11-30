<#
.SYNOPSIS
Deploy bundled fcitx5-theme-collection light/dark WebView skins into a full runtime prefix.
.DESCRIPTION
Copies the deduplicated dual-mode themes under theme/ from the pinned
fcitx5-theme-collection submodule into Prefix/share/fcitx5/skins and installs
attribution/license files into Prefix/licenses/fcitx5-theme-collection.
Does not touch base built-in skins (win32/skins), theme-single/, registration or services.
#>
[CmdletBinding(SupportsShouldProcess, ConfirmImpact = 'Low')]
param(
    [Parameter(Mandatory)][string]$Prefix,
    [string]$Source = ''
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$Source) { $Source = Join-Path $root 'themes/fcitx5-theme-collection' }

foreach ($name in @('Prefix', 'Source')) {
    $value = Get-Variable -Name $name -ValueOnly
    Set-Variable -Name $name -Value ($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($value).Replace('\', '/')) -WhatIf:$false
}

$themeDir = "$Source/theme"
$licenseFile = "$Source/LICENSE.md"
if (!(Test-Path -LiteralPath $themeDir -PathType Container)) {
    throw "Theme collection is not initialized or missing theme/: $Source. Run git submodule update --init --recursive."
}
if (!(Test-Path -LiteralPath $licenseFile -PathType Leaf)) {
    throw "Theme collection license file was not found: $licenseFile"
}

# Skip upstream duplicates where the local Windows-tuned skins in win32/skins/
# (black-gold.conf, win11-fluent.conf) provide better contrast, spacing,
# vertical/horizontal layout compatibility and metadata.
$excludedThemes = @(
    'BlackGold.conf',
    'win11.conf'
)

$themes = @(Get-ChildItem -LiteralPath $themeDir -Filter '*.conf' -File |
    Where-Object { $excludedThemes -notcontains $_.Name } |
    Sort-Object Name)
if (!$themes.Count) {
    throw "No deployable theme files found under: $themeDir"
}

foreach ($item in @($themes) + @(Get-Item -LiteralPath $licenseFile)) {
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Linked theme payload file is not allowed: $($item.FullName)"
    }
}

if (!$PSCmdlet.ShouldProcess($Prefix, "Deploy $($themes.Count) fcitx5-theme-collection skins into '$Prefix/share/fcitx5/skins'")) {
    return
}

$skinDestination = "$Prefix/share/fcitx5/skins"
$licenseDestination = "$Prefix/licenses/fcitx5-theme-collection"
New-Item -ItemType Directory -Force $skinDestination, $licenseDestination | Out-Null

foreach ($theme in $themes) {
    Copy-Item -LiteralPath $theme.FullName -Destination (Join-Path $skinDestination $theme.Name) -Force
}

Copy-Item -LiteralPath $licenseFile -Destination (Join-Path $licenseDestination 'LICENSE.md') -Force
$readmeFile = "$Source/README.md"
if (Test-Path -LiteralPath $readmeFile -PathType Leaf) {
    $readmeItem = Get-Item -LiteralPath $readmeFile
    if ($readmeItem.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        throw "Linked theme payload file is not allowed: $($readmeItem.FullName)"
    }
    Copy-Item -LiteralPath $readmeFile -Destination (Join-Path $licenseDestination 'README.md') -Force
}

Write-Output "Deployed $($themes.Count) full-edition themes into $skinDestination."
