<#
.SYNOPSIS
Build and deploy the AMD64 or ARM64 Pinyin Core, TSF DLLs and WinUI settings application.
.DESCRIPTION
Requires installed build dependencies. Builds Release binaries into a staging
prefix, runs default TSF CTest tests, then copies the runtime tree to Prefix.
For ARM64, builds ARM64 Core/Renderer/Settings/helpers, an ARM64X TSF DLL
(fcitx5-arm64.dll) and optional x86 TSF DLL (fcitx5-x86.dll).
Does not install tools/runtimes, register TSF, stop applications or start services.
.EXAMPLE
./scripts/build-and-deploy.ps1
.EXAMPLE
./scripts/build-and-deploy.ps1 -Architecture ARM64 -Prefix ./dist/arm64 -BuildRoot ./build/arm64 -WhatIf
#>
[CmdletBinding(SupportsShouldProcess, ConfirmImpact = 'Low')]
param(
    [ValidateSet('AMD64', 'ARM64')][string]$Architecture = 'AMD64',
    [string]$Prefix = '',
    [string]$BuildRoot = '',
    [string]$MSYS2Root = 'C:/msys64',
    [string]$LLVMRoot = 'C:/Program Files/LLVM',
    [string]$DependencyPrefix = '',
    [string]$BoostSource = '',
    [ValidateSet('Source', 'Prebuilt')][string]$DataMode = 'Prebuilt',
    [string]$DataArchive = '',
    [ValidateRange(1, 256)][int]$Jobs = 6,
    [switch]$ModernApps,
    [ValidateSet('x64', 'x86', 'arm64')][string[]]$TsfArchitectures = @(),
    [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent

function Resolve-BuildPath([string]$Path) {
    return $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path).TrimEnd('\', '/')
}

function Assert-RepositoryPath([string]$Path) {
    if (!$Path.StartsWith(($root + [IO.Path]::DirectorySeparatorChar), [StringComparison]::OrdinalIgnoreCase)) {
        throw "Build and deployment paths must be inside this repository: $Path"
    }
}

function Assert-DeploymentWritable([string]$Directory) {
    if (!(Test-Path -LiteralPath $Directory)) { return }
    if (!(Get-Item -LiteralPath $Directory).PSIsContainer) {
        throw "Expected a deployment directory: $Directory"
    }
    foreach ($file in Get-ChildItem -LiteralPath $Directory -Recurse -File) {
        try {
            $stream = [IO.File]::Open($file.FullName, [IO.FileMode]::Open,
                [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
            $stream.Dispose()
        } catch {
            throw "Cannot update '$($file.FullName)': file is in use or not writable. Stop Core/Settings using the input indicator, close applications using this DLL, or choose another -Prefix. No process was stopped."
        }
    }
}

function Invoke-BuildCommand([string]$Executable, [string[]]$Arguments) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Executable failed ($LASTEXITCODE): $($Arguments -join ' ')"
    }
}

function Require-BuildTool([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Required build tool was not found: $Path"
    }
    return $Path.Replace('\', '/')
}

$isArm64 = $Architecture -eq 'ARM64'
$primaryTsfArch = if ($isArm64) { 'arm64' } else { 'x64' }
$settingsArch = if ($isArm64) { 'ARM64' } else { 'x64' }
$msysEnvironment = if ($isArm64) { 'clangarm64' } else { 'clang64' }
$primaryTsfDll = if ($isArm64) { 'tsf/fcitx5-arm64.dll' } else { 'tsf/fcitx5-x86_64.dll' }
if (!$TsfArchitectures.Count) {
    $TsfArchitectures = @($primaryTsfArch, 'x86')
}

if (!$Prefix) { $Prefix = Join-Path $root 'dist/pinyin' }
if (!$BuildRoot) { $BuildRoot = Join-Path $root 'build/all' }
$Prefix = Resolve-BuildPath $Prefix
$BuildRoot = Resolve-BuildPath $BuildRoot
Assert-RepositoryPath $Prefix
Assert-RepositoryPath $BuildRoot
if ($Prefix -ieq $BuildRoot -or
    $Prefix.StartsWith(($BuildRoot + '\'), [StringComparison]::OrdinalIgnoreCase) -or
    $BuildRoot.StartsWith(($Prefix + '\'), [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Prefix and BuildRoot must be separate directories without overlap.'
}
$staging = Join-Path $BuildRoot 'prefix'
$tsfBuild = Join-Path $BuildRoot 'tsf'
if ($primaryTsfArch -notin $TsfArchitectures) {
    throw "The $Architecture runtime requires $primaryTsfArch TSF; x86 is an additional frontend."
}
if ('x86' -notin $TsfArchitectures -and
    ((Test-Path -LiteralPath "$staging/tsf/x86/fcitx5-x86.dll") -or
     (Test-Path -LiteralPath "$Prefix/tsf/x86/fcitx5-x86.dll"))) {
    throw "An existing dual-architecture tree requires both $primaryTsfArch and x86 TSF builds. Choose a new prefix/build root for a single-architecture development deployment."
}
if (!$PSCmdlet.ShouldProcess($Prefix,
    "Build $Architecture Release Core/TSF/Settings in '$BuildRoot', run CTest, and deploy the runtime tree")) {
    return
}

Assert-DeploymentWritable $Prefix
Assert-DeploymentWritable $staging
$MSYS2Root = Resolve-BuildPath $MSYS2Root
$LLVMRoot = Resolve-BuildPath $LLVMRoot
if (!$DependencyPrefix -and (Test-Path -LiteralPath "$root/build/deps/$msysEnvironment" -PathType Container)) {
    $DependencyPrefix = "$root/build/deps/$msysEnvironment"
}
if ($DependencyPrefix) { $DependencyPrefix = Resolve-BuildPath $DependencyPrefix }
if ($BoostSource) { $BoostSource = Resolve-BuildPath $BoostSource }
if ($DataArchive) { $DataArchive = Resolve-BuildPath $DataArchive }

$cmake = (Get-Command cmake.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
$git = (Get-Command git.exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
$null = Get-Command magick.exe -CommandType Application -ErrorAction Stop
$ninja = Require-BuildTool "$MSYS2Root/$msysEnvironment/bin/ninja.exe"
$null = Require-BuildTool "$MSYS2Root/$msysEnvironment/bin/clang++.exe"
$clang = Require-BuildTool "$LLVMRoot/bin/clang.exe"
$clangxx = Require-BuildTool "$LLVMRoot/bin/clang++.exe"
$resourceCompiler = Require-BuildTool "$LLVMRoot/bin/llvm-rc.exe"
$vswhere = Require-BuildTool "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
$cmakeVersion = & $cmake --version
if ($LASTEXITCODE -ne 0 -or ($cmakeVersion -join "`n") -notmatch 'cmake version (\d+\.\d+\.\d+)' -or
    [version]$matches[1] -lt [version]'3.27.0') {
    throw 'CMake 3.27 or later is required.'
}
$requiredVs = @('Microsoft.Component.MSBuild')
if ($isArm64) {
    $requiredVs += @(
        'Microsoft.VisualStudio.Component.VC.Tools.ARM64',
        'Microsoft.VisualStudio.Component.VC.Tools.ARM64EC',
        'Microsoft.VisualStudio.Component.VC.ATL.ARM64'
    )
    if ('x86' -in $TsfArchitectures) {
        $requiredVs += @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64', 'Microsoft.VisualStudio.Component.VC.ATLMFC')
    }
} else {
    $requiredVs += @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64', 'Microsoft.VisualStudio.Component.VC.ATLMFC')
}
$visualStudio = & $vswhere -latest -products '*' -requires @requiredVs -property installationPath
if ($LASTEXITCODE -ne 0 -or !$visualStudio) {
    throw "Visual Studio with MSBuild, required C++ tools ($($requiredVs -join ', ')) and Windows SDK is required."
}
$developerCommand = Require-BuildTool "$visualStudio/Common7/Tools/VsDevCmd.bat"
if (!('FcitxBuildEnvironment' -as [type])) {
    Add-Type @'
using System.Runtime.InteropServices;
public static class FcitxBuildEnvironment {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool SetEnvironmentVariable(string name, string value);
}
'@
}
$environmentBefore = @{}
Get-ChildItem Env: | ForEach-Object { $environmentBefore[$_.Name] = $_.Value }
$buildLock = $null
Push-Location $root
try {
    New-Item -ItemType Directory -Force "$root/build" | Out-Null
    try {
        $buildLock = [IO.File]::Open("$root/build/build-and-deploy.lock", [IO.FileMode]::OpenOrCreate,
            [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
    } catch {
        throw 'Another build-and-deploy invocation is running, or the build lock is not writable.'
    }
    Write-Host "[1/5] Initialize pinned submodules and build $Architecture Pinyin Core into staging."
    Invoke-BuildCommand $git @('submodule', 'update', '--init', '--recursive')
    $env:MSYSTEM_PREFIX = "$MSYS2Root/$msysEnvironment"
    $coreParameters = @{
        Architecture = $Architecture
        MSYS2Root = $MSYS2Root; DependencyPrefix = $DependencyPrefix
        Prefix = $staging; BuildRoot = $BuildRoot
        DataMode = $DataMode; DataArchive = $DataArchive; Jobs = $Jobs
        BoostSource = $BoostSource
    }
    & "$PSScriptRoot/build-pinyin.ps1" @coreParameters

    $boostHeaders = if ($DependencyPrefix) { "$DependencyPrefix/include" } else { "$MSYS2Root/$msysEnvironment/include" }
    Write-Host "[2/5] Build primary $primaryTsfArch TSF."
    if ($isArm64) {
        & "$PSScriptRoot/build-tsf.ps1" -Architecture arm64 -BuildRoot $tsfBuild -LLVMRoot $LLVMRoot `
            -BoostSource $BoostSource -BoostHeaders $boostHeaders -Jobs $Jobs -ModernApps:$ModernApps -SkipTests
    } else {
        $developerEnvironment = & cmd.exe /d /c "`"$developerCommand`" -arch=amd64 -host_arch=amd64 >nul && set"
        if ($LASTEXITCODE -ne 0) { throw 'Visual Studio environment initialization failed.' }
        foreach ($line in $developerEnvironment) {
            if ($line -match '^([^=]+)=(.*)$') {
                [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process')
            }
        }
        $localeOptions = @("-DNATIVE_BOOST_HEADERS=$boostHeaders")
        if ($BoostSource) { $localeOptions += "-DFETCHCONTENT_SOURCE_DIR_NATIVE_BOOST=$BoostSource" }
        Invoke-BuildCommand $cmake (@('-S', "$root/win32", '-B', $tsfBuild, '-G', 'Ninja',
            '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_C_COMPILER=$clang", "-DCMAKE_CXX_COMPILER=$clangxx",
            "-DCMAKE_RC_COMPILER=$resourceCompiler", "-DCMAKE_MAKE_PROGRAM=$ninja",
            '-DENABLE_PINYIN_INTEGRATION_TESTS=OFF', "-DENABLE_MODERN_TSF_CATEGORIES=$($ModernApps.IsPresent.ToString().ToUpperInvariant())") + $localeOptions)
        Invoke-BuildCommand $cmake @('--build', $tsfBuild, '-j', "$Jobs")
    }

    Write-Host "[3/5] Build $settingsArch WinUI Settings and stage TSF/Settings."
    $settingsBoostSource = if ($BoostSource) {
        $BoostSource
    } elseif (Test-Path -LiteralPath "$tsfBuild/_deps/native_boost-src" -PathType Container) {
        "$tsfBuild/_deps/native_boost-src"
    } elseif (Test-Path -LiteralPath "$tsfBuild-ec/_deps/native_boost-src" -PathType Container) {
        "$tsfBuild-ec/_deps/native_boost-src"
    } else {
        ''
    }
    & "$PSScriptRoot/build-settings.ps1" -Configuration Release -Architecture $settingsArch -Prefix $staging -BuildRoot "$BuildRoot/settings" -BoostSource $settingsBoostSource -BoostHeaders $boostHeaders
    $tsfX86Build = ''
    if ('x86' -in $TsfArchitectures) {
        $tsfX86Build = Join-Path $BuildRoot 'tsf-x86'
        & "$PSScriptRoot/build-tsf.ps1" -Architecture x86 -BuildRoot $tsfX86Build -LLVMRoot $LLVMRoot `
            -BoostSource $settingsBoostSource -BoostHeaders $boostHeaders `
            -Jobs $Jobs -ModernApps:$ModernApps -SkipTests:$SkipTests
    }
    & "$PSScriptRoot/deploy-tsf.ps1" -Architecture $primaryTsfArch -Prefix $staging -TsfBuild $tsfBuild -TsfX86Build $tsfX86Build

    Write-Host '[4/5] Validate staged outputs and run default CTest tests.'
    foreach ($file in @('bin/Fcitx5.exe', 'lib/fcitx5/libpinyin.dll', 'lib/fcitx5/libchttrans.dll',
            'share/libime/sc.dict', 'lib/libime/zh_CN.lm',
            'share/opencc/s2t.json', 'share/opencc/t2s.json', $primaryTsfDll,
            'setup/Fcitx5SetupHelper.exe', 'setup/Fcitx5Upgrade.exe', 'settings/Fcitx5Settings.exe')) {
        if (!(Test-Path -LiteralPath "$staging/$file" -PathType Leaf)) {
            throw "Missing staged output: $file"
        }
    }
    foreach ($language in @('zh_CN', 'zh_TW', 'ja', 'ko')) {
        if (!(Test-Path -LiteralPath "$staging/share/locale/$language/LC_MESSAGES/fcitx5-windows.mo" -PathType Leaf)) {
            throw "Missing Windows translation catalog: $language"
        }
    }
    if ($tsfX86Build -and !(Test-Path -LiteralPath "$staging/tsf/x86/fcitx5-x86.dll" -PathType Leaf)) {
        throw 'Missing staged x86 TSF DLL.'
    }
    if (!$SkipTests) {
        $ctest = Join-Path (Split-Path $cmake -Parent) 'ctest.exe'
        $null = Require-BuildTool $ctest
        Invoke-BuildCommand $ctest @('--test-dir', $tsfBuild, '--output-on-failure')
    }

    Write-Host '[5/5] Deploy the complete runtime tree.'
    Assert-DeploymentWritable $Prefix
    New-Item -ItemType Directory -Force $Prefix | Out-Null
    foreach ($directory in @('bin', 'lib', 'share', 'settings', 'licenses')) {
        Copy-Item -LiteralPath "$staging/$directory" -Destination $Prefix -Recurse -Force
    }
    & "$PSScriptRoot/deploy-tsf.ps1" -Architecture $primaryTsfArch -Prefix $Prefix -TsfBuild $tsfBuild -TsfX86Build $tsfX86Build
    Write-Output "Deployment ready: $Prefix"
    Write-Output "TSF tests/probes: $tsfBuild/tests"
    Write-Output 'Services were not started. TSF registration and system runtimes were not changed.'
} finally {
    if ($buildLock) { $buildLock.Dispose() }
    Pop-Location
    foreach ($variable in @(Get-ChildItem Env:)) {
        if (!$environmentBefore.ContainsKey($variable.Name)) {
            [Environment]::SetEnvironmentVariable($variable.Name, $null, 'Process')
        }
    }
    foreach ($name in $environmentBefore.Keys) {
        # .NET removes empty values; preserve originally present empty variables.
        if (![FcitxBuildEnvironment]::SetEnvironmentVariable($name, $environmentBefore[$name])) {
            throw "Failed to restore environment variable: $name"
        }
    }
}
