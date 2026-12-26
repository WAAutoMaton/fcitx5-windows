[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$entry = Join-Path $PSScriptRoot 'build-installer.ps1'
$temporary = Join-Path $root "build/installer-script-test $([guid]::NewGuid().ToString('N'))'"
$prefix = Join-Path $temporary 'stage'
$dependencies = Join-Path $temporary 'dependencies'
$output = Join-Path $temporary 'output'
$testState = @{ CompilerCalls = @(); CompilerExitCode = 0; CompilerVersion = '7.1.0'; ExplicitVersion = '7.1.0'; Lookups = @() }
$explicitIscc = Join-Path $temporary 'Inno Setup 7/ISCC.exe'

function Assert-Failure([scriptblock]$Action, [string]$Message) {
    $failure = $null
    try { & $Action | Out-Null } catch { $failure = $_.Exception.Message }
    if (!$failure -or $failure -notlike "*$Message*") {
        throw "Expected failure containing '$Message', got '$failure'."
    }
}

# Exercise packaging without executing a compiler or any installer.
function Get-Command {
    param($Name, $ErrorAction)
    $testState.Lookups += $Name
    if ($Name -eq $explicitIscc) { return [pscustomobject]@{ Source = 'Invoke-ExplicitTestIscc' } }
    if ($Name -eq 'ISCC.exe') { return [pscustomobject]@{ Source = 'Invoke-TestIscc' } }
    Microsoft.PowerShell.Core\Get-Command @PSBoundParameters
}

function Invoke-ExplicitTestIscc {
    if ($args -contains '--version') {
        Set-Variable -Name LASTEXITCODE -Value 0 -Scope 1
        return $testState.ExplicitVersion
    }
    Invoke-TestIscc @args
    Set-Variable -Name LASTEXITCODE -Value $testState.CompilerExitCode -Scope 1
}

function Invoke-TestIscc {
    if ($args -contains '--version') {
        Set-Variable -Name LASTEXITCODE -Value 0 -Scope 1
        return $testState.CompilerVersion
    }
    $testState.CompilerCalls += ,@($args)
    $defines = @{}
    foreach ($argument in $args) {
        if ($argument -match '^/D([^=]+)=(.*)$') { $defines[$matches[1]] = $matches[2] }
    }
    if ($testState.CompilerExitCode -eq 0) {
        Set-Content -LiteralPath (Join-Path $defines.OutputDirectory "$($defines.PackageName).exe") -Value 'mock installer' -Encoding ascii
    }
    Set-Variable -Name LASTEXITCODE -Value $testState.CompilerExitCode -Scope 1
}

try {
    $tokens = $null
    $parseErrors = $null
    [void][Management.Automation.Language.Parser]::ParseFile($entry, [ref]$tokens, [ref]$parseErrors)
    if ($parseErrors.Count) { throw "Parse error in $entry" }
    foreach ($file in @('bin/Fcitx5.exe', 'tsf/fcitx5-x86_64.dll', 'tsf/x86/fcitx5-x86.dll',
            'render/Fcitx5Renderer.exe', 'setup/Fcitx5SetupHelper.exe', 'setup/Fcitx5Upgrade.exe',
            'settings/Fcitx5Settings.exe')) {
        $path = Join-Path $prefix $file
        New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
        Set-Content -LiteralPath $path -Value 'fixture' -Encoding ascii
    }
    foreach ($pair in @(
            @('bin/Fcitx5.exe', 0x8664),
            @('tsf/fcitx5-x86_64.dll', 0x8664),
            @('tsf/x86/fcitx5-x86.dll', 0x14c),
            @('render/Fcitx5Renderer.exe', 0x8664),
            @('setup/Fcitx5SetupHelper.exe', 0x8664),
            @('setup/Fcitx5Upgrade.exe', 0x8664),
            @('settings/Fcitx5Settings.exe', 0x8664))) {
        $bytes = New-Object byte[] 88
        $bytes[0] = 0x4d; $bytes[1] = 0x5a; $bytes[0x3c] = 64
        $bytes[64] = 0x50; $bytes[65] = 0x45
        [BitConverter]::GetBytes([uint16]$pair[1]).CopyTo($bytes, 68)
        [IO.File]::WriteAllBytes((Join-Path $prefix $pair[0]), $bytes)
    }
    Push-Location $temporary
    try {
        $x86Path = Join-Path $prefix 'tsf/x86/fcitx5-x86.dll'
        $x86Bytes = [IO.File]::ReadAllBytes($x86Path)
        Remove-Item -LiteralPath $x86Path
        Assert-Failure { & $entry -Prefix $prefix -Output $output -SkipRuntimes -WhatIf } 'Missing staged installer file: tsf/x86/fcitx5-x86.dll'
        [IO.File]::WriteAllBytes($x86Path, $x86Bytes)
        $renderer = Join-Path $prefix 'render/Fcitx5Renderer.exe'
        $rendererBytes = [IO.File]::ReadAllBytes($renderer)
        Remove-Item -LiteralPath $renderer
        Assert-Failure { & $entry -Prefix $prefix -Output $output -SkipRuntimes -WhatIf } 'Missing staged installer file: render/Fcitx5Renderer.exe'
        [IO.File]::WriteAllBytes($renderer, $rendererBytes)
        $wrongMachine = $x86Bytes.Clone()
        [BitConverter]::GetBytes([uint16]0x8664).CopyTo($wrongMachine, 68)
        [IO.File]::WriteAllBytes($x86Path, $wrongMachine)
        Assert-Failure { & $entry -Prefix $prefix -Output $output -SkipRuntimes } 'PE machine mismatch'
        [IO.File]::WriteAllBytes($x86Path, $x86Bytes)
        & $entry -Prefix './stage' -Dependencies './dependencies' -Output './output' -SkipRuntimes -WhatIf
        & $entry -Prefix './stage' -Dependencies './dependencies' -Output './output' -SkipRuntimes -RebootUpgrade -WhatIf
        & $entry -Prefix './stage' -Dependencies './dependencies' -Output './output' -SkipRuntimes -RebootUpgrade:$false -WhatIf
        if ((Test-Path $output) -or (Test-Path "$prefix/setup/managed-install") -or $testState.CompilerCalls.Count -or $testState.Lookups.Count) {
            throw 'WhatIf wrote packaging files or invoked the compiler.'
        }
        Assert-Failure { & $entry -Prefix $prefix -Dependencies $dependencies -Output $output -WhatIf } 'Missing installer dependency: vc_redist.x64.exe'
        $testState.CompilerVersion = '6.7.1'
        Assert-Failure { & $entry -Prefix $prefix -Output $output -SkipRuntimes } 'Inno Setup 7 is required'
        if ((Test-Path $output) -or (Test-Path "$prefix/setup/managed-install") -or $testState.CompilerCalls.Count) {
            throw 'Unsupported compiler wrote packaging files or compiled the installer.'
        }
        $testState.Lookups = @()
        & $entry -IsccPath $explicitIscc -Prefix $prefix -Dependencies $dependencies -Output $output -PackageVersion '0.1.2.0' -SkipRuntimes | Out-Null
        if ($testState.Lookups.Count -ne 1 -or $testState.Lookups[0] -ne $explicitIscc) {
            throw 'Explicit compiler path was not used exclusively.'
        }
        $testState.ExplicitVersion = '6.7.1'
        Assert-Failure { & $entry -IsccPath $explicitIscc -Prefix $prefix -Output $output -SkipRuntimes } 'Inno Setup 7 is required'
        $testState.ExplicitVersion = '7.1.0'
        $testState.CompilerVersion = '7.1.0'
        $lite = 'Fcitx5-0.1.2.0-x86_64-no-runtime-setup'
        if ($testState.CompilerCalls.Count -ne 1 -or $testState.CompilerCalls[0] -notcontains '/DBundleRuntimes=0') {
            throw 'No-runtime package did not disable runtime bundling.'
        }
        if (Test-Path $dependencies) { throw 'No-runtime packaging created the dependency directory.' }
        $runtimeManifest = Get-Content -Raw -LiteralPath "$output/metadata/$lite.runtime.json" | ConvertFrom-Json
        if ($runtimeManifest.architecture -ne 'x64' -or $runtimeManifest.files.Count -lt 5 -or
            @($runtimeManifest.files | Where-Object path -eq 'tsf/x86/fcitx5-x86.dll').Count -ne 1 -or
            $runtimeManifest.dependencies.Count -ne 0 -or
            @($runtimeManifest.files | Where-Object path -eq 'setup/Fcitx5Upgrade.exe').Count) {
            throw 'Incorrect runtime file manifest or maintenance host was included in the runtime payload.'
        }
        foreach ($record in $runtimeManifest.files) {
            if ((Get-FileHash -LiteralPath (Join-Path $prefix $record.path) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $record.sha256) {
                throw "Incorrect runtime file digest: $($record.path)"
            }
        }
        # Full packages must own plugin DLLs, data and licenses just like Core files.
        foreach ($relative in @('plugins/example/lib/fcitx5/example.dll',
                'plugins/example/share/libime/example.dict', 'plugins/example/licenses/LICENSE')) {
            $file = Join-Path $prefix $relative
            New-Item -ItemType Directory -Force (Split-Path $file) | Out-Null
            [IO.File]::WriteAllText($file, 'plugin fixture')
        }
        New-Item -ItemType Directory -Force $dependencies | Out-Null
        Set-Content -LiteralPath "$dependencies/vc_redist.x64.exe" -Value 'fixture' -Encoding ascii
        Assert-Failure { & $entry -Prefix $prefix -Dependencies $dependencies -Output $output -WhatIf } 'Missing installer dependency: WindowsAppRuntimeInstall-x64.exe'
        Set-Content -LiteralPath "$dependencies/WindowsAppRuntimeInstall-x64.exe" -Value 'fixture' -Encoding ascii
        & $entry -Prefix $prefix -Dependencies $dependencies -Output $output -PackageVersion '0.1.2.0' | Out-Null
        $bundled = 'Fcitx5-0.1.2.0-x86_64-setup'
        $fullManifest = Get-Content -Raw -LiteralPath "$output/metadata/$bundled.runtime.json" | ConvertFrom-Json
        foreach ($relative in @('render/Fcitx5Renderer.exe', 'plugins/example/lib/fcitx5/example.dll',
                'plugins/example/share/libime/example.dict', 'plugins/example/licenses/LICENSE')) {
            if (@($fullManifest.files | Where-Object path -eq $relative).Count -ne 1) {
                throw "Full installer is missing runtime payload: $relative"
            }
        }
        if ($testState.CompilerCalls.Count -ne 2 -or $testState.CompilerCalls[1] -notcontains '/DBundleRuntimes=1') {
            throw 'Default package did not enable runtime bundling.'
        }
        foreach ($package in @($lite, $bundled)) {
            $runtimeFlag = if ($package -eq $lite) { 0 } else { 1 }
            $compilerCall = $testState.CompilerCalls[$runtimeFlag]
            if ($compilerCall -notcontains '/DRebootUpgrade=1') {
                throw "Reboot upgrade was not enabled by default for $package."
            }
            $manifest = Get-Content -LiteralPath "$output/$package.manifest.txt"
            if ($manifest -notcontains "package=$package" -or $manifest -notcontains "bundle-runtimes=$runtimeFlag" -or $manifest -notcontains 'inno=7.1.0' -or $manifest -notcontains 'reboot-upgrade=1') {
                throw "Incorrect or overwritten manifest for $package."
            }
            $hash = (Get-FileHash -LiteralPath "$output/$package.exe" -Algorithm SHA256).Hash.ToLowerInvariant()
            if ((Get-Content -LiteralPath "$output/$package.exe.sha256").Trim() -ne "$hash  $package.exe") {
                throw "Incorrect checksum for $package."
            }
        }
        & $entry -Prefix $prefix -Dependencies $dependencies -Output $output -PackageName 'custom-no-runtime' -SkipRuntimes -RebootUpgrade | Out-Null
        if (!(Test-Path -LiteralPath "$output/custom-no-runtime.manifest.txt")) { throw 'Custom package name was ignored.' }
        if ($testState.CompilerCalls[-1] -notcontains '/DRebootUpgrade=1') { throw 'Explicit reboot-upgrade enablement was not passed to Inno.' }
        & $entry -Prefix $prefix -Dependencies $dependencies -Output $output -PackageName 'disabled-reboot-upgrade' -SkipRuntimes -RebootUpgrade:$false | Out-Null
        if ($testState.CompilerCalls[-1] -notcontains '/DRebootUpgrade=0' -or
            (Get-Content -LiteralPath "$output/disabled-reboot-upgrade.manifest.txt") -notcontains 'reboot-upgrade=0') {
            throw 'Explicit reboot-upgrade disablement was not reflected in Inno and the manifest.'
        }
        $testState.CompilerExitCode = 9
        Assert-Failure { & $entry -Prefix $prefix -Dependencies $dependencies -Output $output -SkipRuntimes } 'ISCC failed (9)'

        # Exercise the ARM64 dual-TSF payload path (ARM64X + x86) independently of x64.
        function Write-Arm64XPeFixture([string]$Destination) {
            # Minimal valid PE32+ ARM64 image with a LoadConfig and Version-1 DVRT
            # carrying IMAGE_DYNAMIC_RELOCATION_ARM64X (Symbol = 6).
            $peOffset = 0x40
            $optionalStart = $peOffset + 24
            $optionalSize = 0xF0
            $sectionStart = $optionalStart + $optionalSize
            $rawOffset = 0x200
            $rawSize = 0x200
            $bytes = New-Object byte[] ($rawOffset + $rawSize)
            $bytes[0] = 0x4d; $bytes[1] = 0x5a
            [BitConverter]::GetBytes([uint32]$peOffset).CopyTo($bytes, 0x3c)
            $bytes[$peOffset] = 0x50; $bytes[$peOffset + 1] = 0x45
            [BitConverter]::GetBytes([uint16]0xaa64).CopyTo($bytes, $peOffset + 4)
            [BitConverter]::GetBytes([uint16]1).CopyTo($bytes, $peOffset + 6)
            [BitConverter]::GetBytes([uint16]$optionalSize).CopyTo($bytes, $peOffset + 20)
            [BitConverter]::GetBytes([uint16]0x020b).CopyTo($bytes, $optionalStart)
            [BitConverter]::GetBytes([uint32]16).CopyTo($bytes, $optionalStart + 108)
            # LoadConfig RVA = 0x1000, Size = 0x138.
            [BitConverter]::GetBytes([uint32]0x1000).CopyTo($bytes, $optionalStart + 192)
            [BitConverter]::GetBytes([uint32]0x138).CopyTo($bytes, $optionalStart + 196)
            # Single section: VirtualSize=0x200, VirtualAddress=0x1000, SizeOfRawData=0x200, PointerToRawData=0x200.
            [BitConverter]::GetBytes([uint32]0x200).CopyTo($bytes, $sectionStart + 8)
            [BitConverter]::GetBytes([uint32]0x1000).CopyTo($bytes, $sectionStart + 12)
            [BitConverter]::GetBytes([uint32]$rawSize).CopyTo($bytes, $sectionStart + 16)
            [BitConverter]::GetBytes([uint32]$rawOffset).CopyTo($bytes, $sectionStart + 20)
            # IMAGE_LOAD_CONFIG_DIRECTORY64 at rawOffset.
            [BitConverter]::GetBytes([uint32]0x138).CopyTo($bytes, $rawOffset)
            [BitConverter]::GetBytes([uint32]0x140).CopyTo($bytes, $rawOffset + 0xe0)
            [BitConverter]::GetBytes([uint16]1).CopyTo($bytes, $rawOffset + 0xe4)
            # IMAGE_DYNAMIC_RELOCATION_TABLE at rawOffset + 0x140: Version=1, Size=16.
            $dvrt = $rawOffset + 0x140
            [BitConverter]::GetBytes([uint32]1).CopyTo($bytes, $dvrt)
            [BitConverter]::GetBytes([uint32]16).CopyTo($bytes, $dvrt + 4)
            # IMAGE_DYNAMIC_RELOCATION64: Symbol=6 (ARM64X), BaseRelocSize=4.
            [BitConverter]::GetBytes([uint64]6).CopyTo($bytes, $dvrt + 8)
            [BitConverter]::GetBytes([uint32]4).CopyTo($bytes, $dvrt + 16)
            [IO.File]::WriteAllBytes($Destination, $bytes)
        }
        $testState.CompilerExitCode = 0
        $arm64Prefix = Join-Path $temporary 'stage-arm64'
        $arm64Dependencies = Join-Path $temporary 'dependencies-arm64'
        $arm64Output = Join-Path $temporary 'output-arm64'
        foreach ($relative in @('bin/Fcitx5.exe', 'tsf/fcitx5-arm64.dll',
                'render/Fcitx5Renderer.exe',
                'setup/Fcitx5SetupHelper.exe', 'setup/Fcitx5Upgrade.exe',
                'settings/Fcitx5Settings.exe')) {
            $file = Join-Path $arm64Prefix $relative
            New-Item -ItemType Directory -Force (Split-Path $file) | Out-Null
            $bytes = New-Object byte[] 88
            $bytes[0] = 0x4d; $bytes[1] = 0x5a; $bytes[0x3c] = 64
            $bytes[64] = 0x50; $bytes[65] = 0x45
            [BitConverter]::GetBytes([uint16]0xaa64).CopyTo($bytes, 68)
            [IO.File]::WriteAllBytes($file, $bytes)
        }
        # Missing x86 TSF DLL must fail for ARM64 packages.
        Assert-Failure { & $entry -Architecture arm64 -Prefix $arm64Prefix -Output $arm64Output -PackageVersion '0.1.3.0' -SkipRuntimes -WhatIf } 'Missing staged installer file: tsf/x86/fcitx5-x86.dll'
        $arm64X86Dll = Join-Path $arm64Prefix 'tsf/x86/fcitx5-x86.dll'
        New-Item -ItemType Directory -Force (Split-Path $arm64X86Dll) | Out-Null
        [IO.File]::WriteAllBytes($arm64X86Dll, $x86Bytes)
        # Pure ARM64 (non-ARM64X) fcitx5-arm64.dll must be rejected.
        Assert-Failure { & $entry -Architecture arm64 -Prefix $arm64Prefix -Output $arm64Output -PackageVersion '0.1.3.0' -SkipRuntimes } 'not ARM64X'
        Write-Arm64XPeFixture (Join-Path $arm64Prefix 'tsf/fcitx5-arm64.dll')
        $beforeArm64Calls = $testState.CompilerCalls.Count
        & $entry -Architecture arm64 -Prefix $arm64Prefix -Output $arm64Output -PackageVersion '0.1.3.0' -SkipRuntimes | Out-Null
        $arm64Lite = 'Fcitx5-0.1.3.0-aarch64-no-runtime-setup'
        $arm64Manifest = Get-Content -Raw -LiteralPath "$arm64Output/metadata/$arm64Lite.runtime.json" | ConvertFrom-Json
        if ($arm64Manifest.architecture -ne 'arm64' -or
            @($arm64Manifest.files | Where-Object path -eq 'tsf/fcitx5-arm64.dll').Count -ne 1 -or
            @($arm64Manifest.files | Where-Object path -eq 'tsf/x86/fcitx5-x86.dll').Count -ne 1 -or
            @($arm64Manifest.files | Where-Object path -match 'fcitx5-x86_64').Count -ne 0 -or
            $arm64Manifest.dependencies.Count -ne 0) {
            throw 'ARM64 no-runtime package contains an incorrect architecture or dependency manifest.'
        }
        if ($testState.CompilerCalls.Count -ne ($beforeArm64Calls + 1) -or
            $testState.CompilerCalls[-1] -notcontains '/DIsArm64=1') {
            throw 'ARM64 package did not select the ARM64 Inno Setup configuration.'
        }
        foreach ($record in $arm64Manifest.files) {
            if ((Get-FileHash -LiteralPath (Join-Path $arm64Prefix $record.path) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $record.sha256) {
                throw "Incorrect ARM64 runtime file digest: $($record.path)"
            }
        }

        New-Item -ItemType Directory -Force $arm64Dependencies | Out-Null
        Set-Content -LiteralPath "$arm64Dependencies/vc_redist.arm64.exe" -Value 'fixture' -Encoding ascii
        Set-Content -LiteralPath "$arm64Dependencies/WindowsAppRuntimeInstall-arm64.exe" -Value 'fixture' -Encoding ascii
        & $entry -Architecture arm64 -Prefix $arm64Prefix -Dependencies $arm64Dependencies -Output $arm64Output -PackageVersion '0.1.3.1' | Out-Null
        $arm64Full = Get-Content -Raw -LiteralPath "$arm64Output/metadata/Fcitx5-0.1.3.1-aarch64-setup.runtime.json" | ConvertFrom-Json
        if ($arm64Full.architecture -ne 'arm64' -or
            @($arm64Full.dependencies | Where-Object path -eq 'vc_redist.arm64.exe').Count -ne 1 -or
            @($arm64Full.dependencies | Where-Object path -eq 'WindowsAppRuntimeInstall-arm64.exe').Count -ne 1) {
            throw 'ARM64 bundled-runtime package has incorrect architecture-specific dependencies.'
        }
        Write-Output 'PASS: x64 and ARM64 (ARM64X + x86) package layouts, PE validation, architecture-specific runtime dependencies, manifests, checksums, compiler selection and WhatIf.'
    } finally { Pop-Location }
} finally {
    $resolved = [IO.Path]::GetFullPath($temporary)
    if (!$resolved.StartsWith(($root + '\build\'), [StringComparison]::OrdinalIgnoreCase)) {
        throw "Unexpected cleanup path: $resolved"
    }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}
