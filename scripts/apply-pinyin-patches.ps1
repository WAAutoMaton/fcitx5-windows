[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$lock = Get-Content "$root/cmake/pinyin-lock.json" -Raw | ConvertFrom-Json
$patches = @{
    'fcitx5' = @('fcitx5-windows-paths.patch', 'fcitx5-dynamic-log-level.patch')
    'libime' = 'libime-windows.patch'
    'fcitx5-chinese-addons' = @('chinese-addons-windows.patch', 'chinese-addons-windows-table.patch', 'chinese-addons-windows-chttrans.patch')
    'fcitx5-hangul' = 'fcitx5-hangul-windows.patch'
    'fcitx5-mozc' = 'fcitx5-mozc-windows.patch'
    'fcitx5-mozc-protobuf' = '../plugins/fcitx5-mozc/patches/protobuf.patch'
    'fcitx5-rime' = 'fcitx5-rime-windows.patch'
    'fcitx5-skk' = 'fcitx5-skk-windows.patch'
    'fcitx5-zhuyin' = 'fcitx5-zhuyin-windows.patch'
}
foreach ($repository in $patches.Keys) {
    if ($repository -eq 'fcitx5-chinese-addons') {
        $source = "$root/plugins/fcitx5-chinese-addons"
    } elseif ($repository -eq 'fcitx5-mozc-protobuf') {
        $source = "$root/plugins/fcitx5-mozc/protobuf"
    } elseif ($repository -in @('fcitx5-hangul', 'fcitx5-mozc', 'fcitx5-rime', 'fcitx5-skk', 'fcitx5-zhuyin')) {
        $source = "$root/plugins/$repository"
    } else {
        $source = Join-Path $root $repository
    }
    $revision = & git -C $source rev-parse HEAD
    if ($LASTEXITCODE -ne 0 -or $revision -ne $lock.repositories.$repository) {
        throw "Unexpected $repository revision. Initialize the pinned submodules first."
    }
    foreach ($patchName in @($patches[$repository])) {
        $patch = Join-Path "$root/patches" $patchName
        $previous = $ErrorActionPreference
        try {
            $ErrorActionPreference = 'Continue'
            & git -C $source apply --reverse --check $patch 2>$null
            $alreadyApplied = $LASTEXITCODE -eq 0
        } finally { $ErrorActionPreference = $previous }
        if ($alreadyApplied) {
            Write-Host "$repository compatibility patch is already applied: $patchName"
            continue
        }
        & git -C $source apply --check $patch
        if ($LASTEXITCODE -ne 0) {
            throw "Cannot apply $patch; preserve and inspect the existing submodule changes."
        }
        & git -C $source apply $patch
        if ($LASTEXITCODE -ne 0) { throw "Failed to apply $patch" }
    }
}
