[CmdletBinding(SupportsShouldProcess)]
param(
    [ValidateSet('x64', 'x86', 'arm64', 'arm64ec')][string]$Architecture = 'x64',
    [string]$BuildRoot = '',
    [string]$LLVMRoot = 'C:/Program Files/LLVM',
    [string]$BoostSource = '',
    [string]$BoostHeaders = '',
    [ValidateRange(1, 256)][int]$Jobs = 6,
    [switch]$ModernApps,
    [switch]$PureArm64,
    [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$BuildRoot) { $BuildRoot = "$root/build/tsf-$Architecture" }
$BuildRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildRoot)
$LLVMRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($LLVMRoot).Replace('\', '/')
if ($BoostSource) { $BoostSource = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BoostSource) }
if ($BoostHeaders) { $BoostHeaders = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BoostHeaders) }
$buildArm64X = ($Architecture -eq 'arm64') -and (!$PureArm64)
$actionLabel = if ($buildArm64X) { 'Build and test ARM64X TSF (ARM64 + ARM64EC) in separate CMake trees' } else { "Build and test $Architecture TSF in a separate CMake tree" }
if (!$PSCmdlet.ShouldProcess($BuildRoot, $actionLabel)) { return }
$cache = Join-Path $BuildRoot 'CMakeCache.txt'
if (Test-Path -LiteralPath $cache) {
    $cached = Select-String -LiteralPath $cache -Pattern '^TSF_ARCH:STRING=(.+)$'
    if (!$cached -or $cached.Matches[0].Groups[1].Value -ne $Architecture) {
        throw 'Build tree architecture is unknown or different; choose a new -BuildRoot.'
    }
}
$vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
$requiredComponents = switch ($Architecture) {
    'arm64' {
        if ($buildArm64X) {
            @(
                'Microsoft.VisualStudio.Component.VC.Tools.ARM64',
                'Microsoft.VisualStudio.Component.VC.Tools.ARM64EC',
                'Microsoft.VisualStudio.Component.VC.ATL.ARM64'
            )
        } else {
            @(
                'Microsoft.VisualStudio.Component.VC.Tools.ARM64',
                'Microsoft.VisualStudio.Component.VC.ATL.ARM64'
            )
        }
    }
    'arm64ec' {
        @(
            'Microsoft.VisualStudio.Component.VC.Tools.ARM64',
            'Microsoft.VisualStudio.Component.VC.Tools.ARM64EC',
            'Microsoft.VisualStudio.Component.VC.ATL.ARM64'
        )
    }
    default {
        @(
            'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
            'Microsoft.VisualStudio.Component.VC.ATLMFC'
        )
    }
}
$vs = & $vswhere -latest -products '*' -requires @requiredComponents -property installationPath
if ($LASTEXITCODE -ne 0 -or !$vs) {
    throw "Visual Studio C++ tools ($($requiredComponents -join ', ')) and Windows SDK are required for $Architecture."
}
$cmake = (Get-Command cmake.exe -CommandType Application | Select-Object -First 1).Source
$ninja = (Get-Command ninja.exe -CommandType Application | Select-Object -First 1).Source
$before = @{}
Get-ChildItem Env: | ForEach-Object { $before[$_.Name] = $_.Value }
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
function Invoke-TsfBuild([string]$Executable, [string[]]$Arguments) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Executable failed ($LASTEXITCODE)." }
}
function Assert-StaticArm64EcSlice([string]$SliceBuildRoot, [string]$ReadObjPath) {
    foreach ($lib in @(
            "$SliceBuildRoot/dll/fcitx5-arm64ec-slice.lib",
            "$SliceBuildRoot/tsf/tsf.lib",
            "$SliceBuildRoot/i18n/windows_i18n.lib",
            "$SliceBuildRoot/boost_locale.lib",
            "$SliceBuildRoot/windows_diagnostic.lib")) {
        if (!(Test-Path -LiteralPath $lib -PathType Leaf)) {
            throw "Missing ARM64EC slice library: $lib"
        }
        $directives = & $ReadObjPath --coff-directives $lib
        if ($LASTEXITCODE -ne 0) { throw "Failed to inspect COFF directives in '$lib' ($LASTEXITCODE)." }
        $forbidden = @($directives | Select-String -Pattern '(?i)/DEFAULTLIB:"?(msvcrt[d]?|msvcprt[d]?|vcruntime140[^\s"]*|msvcp140[^\s"]*|ucrtbase[d]?)(\.lib)?"?')
        if ($forbidden.Count) {
            throw "ARM64EC slice '$lib' must use static CRT; found dynamic CRT directive: $($forbidden[0].Line.Trim())"
        }
    }
}
try {
    $target = switch ($Architecture) {
        'x86' { 'x86' }
        'arm64' { 'arm64' }
        'arm64ec' { 'arm64' }
        default { 'amd64' }
    }
    $hostArchitecture = 'amd64'
    if ($env:PROCESSOR_ARCHITECTURE -eq 'ARM64') {
        $msvcTargetDir = if ($target -eq 'amd64') { 'x64' } else { $target }
        $hasArm64Host = @(Get-ChildItem "$vs/VC/Tools/MSVC/*/bin/Hostarm64/$msvcTargetDir/link.exe" -ErrorAction SilentlyContinue).Count -gt 0
        if ($hasArm64Host) {
            $hostArchitecture = 'arm64'
        }
    }
    $variables = & cmd.exe /d /c "`"$vs/Common7/Tools/VsDevCmd.bat`" -arch=$target -host_arch=$hostArchitecture >nul && set"
    if ($LASTEXITCODE -ne 0) { throw 'Visual Studio environment initialization failed.' }
    foreach ($line in $variables) {
        if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1], $matches[2], 'Process') }
    }
    $options = @()
    if ($BoostSource) { $options += "-DFETCHCONTENT_SOURCE_DIR_NATIVE_BOOST=$BoostSource" }
    if ($BoostHeaders) { $options += "-DNATIVE_BOOST_HEADERS=$BoostHeaders" }
    $readobj = "$LLVMRoot/bin/llvm-readobj.exe"
    if ($buildArm64X) {
        $ecBuildRoot = "$BuildRoot-ec"
        $ecCache = Join-Path $ecBuildRoot 'CMakeCache.txt'
        if (Test-Path -LiteralPath $ecCache) {
            $cachedEc = Select-String -LiteralPath $ecCache -Pattern '^TSF_ARCH:STRING=(.+)$'
            if (!$cachedEc -or $cachedEc.Matches[0].Groups[1].Value -ne 'arm64ec') {
                throw "ARM64EC slice build tree '$ecBuildRoot' has a different architecture; choose a new -BuildRoot."
            }
        }
        Invoke-TsfBuild $cmake (@('-S', "$root/win32", '-B', $ecBuildRoot, '-G', 'Ninja',
            "-DCMAKE_TOOLCHAIN_FILE=$root/cmake/tsf-arm64ec.cmake", '-DCMAKE_BUILD_TYPE=Release',
            "-DCMAKE_C_COMPILER=$LLVMRoot/bin/clang.exe", "-DCMAKE_CXX_COMPILER=$LLVMRoot/bin/clang++.exe",
            "-DCMAKE_RC_COMPILER=$LLVMRoot/bin/llvm-rc.exe", "-DCMAKE_MAKE_PROGRAM=$ninja",
            '-DTSF_ARCH=arm64ec', "-DENABLE_MODERN_TSF_CATEGORIES=$($ModernApps.IsPresent.ToString().ToUpperInvariant())") + $options)
        Invoke-TsfBuild $cmake @('--build', $ecBuildRoot, '-j', "$Jobs")
        Assert-StaticArm64EcSlice -SliceBuildRoot $ecBuildRoot -ReadObjPath $readobj
        $options += "-DTSF_ARM64EC_BUILD_DIR=$ecBuildRoot"
        if (!$BoostSource -and (Test-Path -LiteralPath "$ecBuildRoot/_deps/native_boost-src" -PathType Container)) {
            $options += "-DFETCHCONTENT_SOURCE_DIR_NATIVE_BOOST=$ecBuildRoot/_deps/native_boost-src"
        }
    }
    Invoke-TsfBuild $cmake (@('-S', "$root/win32", '-B', $BuildRoot, '-G', 'Ninja',
        "-DCMAKE_TOOLCHAIN_FILE=$root/cmake/tsf-$Architecture.cmake", '-DCMAKE_BUILD_TYPE=Release',
        "-DCMAKE_C_COMPILER=$LLVMRoot/bin/clang.exe", "-DCMAKE_CXX_COMPILER=$LLVMRoot/bin/clang++.exe",
        "-DCMAKE_RC_COMPILER=$LLVMRoot/bin/llvm-rc.exe", "-DCMAKE_MAKE_PROGRAM=$ninja",
        "-DTSF_ARCH=$Architecture", "-DENABLE_MODERN_TSF_CATEGORIES=$($ModernApps.IsPresent.ToString().ToUpperInvariant())") + $options)
    Invoke-TsfBuild $cmake @('--build', $BuildRoot, '-j', "$Jobs")
    if ($Architecture -eq 'arm64ec') {
        Assert-StaticArm64EcSlice -SliceBuildRoot $BuildRoot -ReadObjPath $readobj
        return
    }
    $name = switch ($Architecture) {
        'x86' { 'fcitx5-x86.dll' }
        'arm64' { 'fcitx5-arm64.dll' }
        default { 'fcitx5-x86_64.dll' }
    }
    $dllCheckArch = if ($buildArm64X) { 'arm64x' } else { $Architecture }
    & "$root/win32/scripts/check-tsf-runtime.ps1" -DllPath "$BuildRoot/dll/$name" -ReadObjPath $readobj -Architecture $dllCheckArch
    if (!$SkipTests) {
        Invoke-TsfBuild (Join-Path (Split-Path $cmake) 'ctest.exe') @('--test-dir', $BuildRoot, '--output-on-failure')
    }
} finally {
    foreach ($variable in @(Get-ChildItem Env:)) {
        if (!$before.ContainsKey($variable.Name)) { [Environment]::SetEnvironmentVariable($variable.Name, $null, 'Process') }
    }
    foreach ($name in $before.Keys) {
        if (![FcitxBuildEnvironment]::SetEnvironmentVariable($name, $before[$name])) {
            throw "Failed to restore environment variable: $name"
        }
    }
}
