[CmdletBinding()]
param(
    [string]$MSYS2Root = 'C:/msys64',
    [ValidateSet('AMD64', 'ARM64')][string]$Architecture = 'AMD64',
    [string]$DependencyPrefix = '',
    [string]$Prefix = '',
    [string]$BuildRoot = '',
    [ValidateSet('Source', 'Prebuilt')][string]$DataMode = 'Source',
    [string]$DataArchive = '',
    [string]$BoostSource = '',
    [int]$Jobs = 6
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$Prefix) { $Prefix = "$root/dist/pinyin" }
if (!$BuildRoot) { $BuildRoot = "$root/build" }
$BuildRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildRoot).Replace('\', '/')
if (!$BuildRoot.StartsWith(([IO.Path]::GetFullPath($root).Replace('\', '/') + '/'), [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The build root must be inside this repository.'
}
$Prefix = [IO.Path]::GetFullPath($Prefix).Replace('\', '/')
if (!$Prefix.StartsWith(([IO.Path]::GetFullPath($root).Replace('\', '/') + '/'), [StringComparison]::OrdinalIgnoreCase)) {
    throw 'The installation prefix must be inside this repository.'
}
$environment = if ($Architecture -eq 'ARM64') { 'clangarm64' } else { 'clang64' }
$sysroot = "$MSYS2Root/$environment"
if (!(Test-Path "$sysroot/bin/clang++.exe")) { throw "MSYS2 $environment is required." }
$lock = Get-Content "$root/cmake/pinyin-lock.json" -Raw | ConvertFrom-Json

function Invoke-Checked([string]$Executable, [string[]]$Arguments) {
    $previous = $ErrorActionPreference
    try {
        $ErrorActionPreference = 'Continue'
        & $Executable @Arguments
        $status = $LASTEXITCODE
    } finally { $ErrorActionPreference = $previous }
    if ($status -ne 0) { throw "$Executable failed ($status): $($Arguments -join ' ')" }
}

function Get-VerifiedArchive([string[]]$Urls, [string]$Destination, [string]$Hash,
                             [string[]]$LocalArchives = @()) {
    if ((Test-Path -LiteralPath $Destination -PathType Leaf) -and
        (Get-FileHash -LiteralPath $Destination -Algorithm SHA256).Hash -eq $Hash) {
        Write-Host "Using verified archive cache: $Destination"
        return
    }
    foreach ($archive in $LocalArchives) {
        if ((Test-Path -LiteralPath $archive -PathType Leaf) -and
            (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -eq $Hash) {
            Copy-Item -LiteralPath $archive -Destination $Destination -Force
            Write-Host "Reused verified local archive: $archive"
            return
        }
    }
    $candidates = [Collections.Generic.List[string]]::new()
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($candidate in $Urls) {
        if ($candidate -and $seen.Add($candidate)) { $candidates.Add($candidate) }
    }
    if (!$candidates.Count) {
        throw "No download URL configured for $Destination"
    }
    $download = "$Destination.download"
    $errors = [Collections.Generic.List[string]]::new()
    foreach ($url in $candidates) {
        if (Test-Path -LiteralPath $download) {
            Remove-Item -LiteralPath $download -Force -ErrorAction SilentlyContinue
        }
        try {
            Invoke-Checked 'curl.exe' @('-fL', '--retry', '2', '--connect-timeout', '15', '--max-time', '1200', '-o', $download, $url)
            if ((Get-FileHash -LiteralPath $download -Algorithm SHA256).Hash -ne $Hash) {
                throw "SHA256 mismatch: $url"
            }
            Move-Item -LiteralPath $download -Destination $Destination -Force
            return
        } catch {
            if (Test-Path -LiteralPath $download) {
                Remove-Item -LiteralPath $download -Force -ErrorAction SilentlyContinue
            }
            $message = $_.Exception.Message
            $errors.Add("${url}: $message")
            Write-Warning "Archive download failed from ${url}: $message"
        }
    }
    throw "Failed to download verified archive for $Destination after $($candidates.Count) source(s): $($errors -join '; ')"
}

& "$PSScriptRoot/apply-pinyin-patches.ps1"
$oldPath = $env:PATH
$oldMSYS2Root = $env:MSYS2_ROOT
$oldMSYSTEMPrefix = $env:MSYSTEM_PREFIX
try {
    $env:MSYS2_ROOT = $MSYS2Root
    $env:MSYSTEM_PREFIX = $sysroot
    $runtimeDirectories = @("$sysroot/bin")
    if ($DependencyPrefix) { $runtimeDirectories = @("$DependencyPrefix/bin") + $runtimeDirectories }
    $env:PATH = "$Prefix/bin;" + ($runtimeDirectories -join ';') + ";$MSYS2Root/usr/bin;$oldPath"
    $common = @('-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', "-DCMAKE_INSTALL_PREFIX=$Prefix",
        "-DCMAKE_C_COMPILER=$sysroot/bin/clang.exe", "-DCMAKE_CXX_COMPILER=$sysroot/bin/clang++.exe",
        "-DCMAKE_MAKE_PROGRAM=$sysroot/bin/ninja.exe")
    $localeOptions = @()
    if ($BoostSource) { $localeOptions += "-DFETCHCONTENT_SOURCE_DIR_NATIVE_BOOST=$([IO.Path]::GetFullPath($BoostSource))" }
    Invoke-Checked 'cmake' (@('-S', $root, '-B', "$BuildRoot/pinyin-core", "-DARCH=$Architecture",
        '-DENABLE_WINDOWS_ASCII_FALLBACK=OFF', '-DENABLE_KEYBOARD=OFF',
        "-DWINDOWS_DEPENDENCY_PREFIX=$DependencyPrefix") + $common + $localeOptions)
    Invoke-Checked 'cmake' @('--build', "$BuildRoot/pinyin-core", '-j', "$Jobs")
    Invoke-Checked 'cmake' @('--install', "$BuildRoot/pinyin-core")

    if ($DataMode -eq 'Source') {
        foreach ($data in $lock.sourceData) {
            $sourceUrls = @("https://download.fcitx-im.org/data/$($data.file)")
            if ($data.PSObject.Properties['fallbackUrls'] -and $data.fallbackUrls) {
                $sourceUrls += @($data.fallbackUrls)
            }
            Get-VerifiedArchive $sourceUrls "$root/libime/data/$($data.file)" $data.sha256
        }
    }
    $dependencyOptions = @("-DCMAKE_TOOLCHAIN_FILE=$root/cmake/pinyin-toolchain.cmake",
        "-DWINDOWS_DEPENDENCY_PREFIX=$DependencyPrefix", '-DCMAKE_CXX_FLAGS=-fexperimental-library',
        '-DENABLE_TEST=OFF')
    $enableData = if ($DataMode -eq 'Source') { 'ON' } else { 'OFF' }
    Invoke-Checked 'cmake' (@('-S', "$root/libime", '-B', "$BuildRoot/pinyin-libime",
        "-DENABLE_DATA=$enableData", '-DENABLE_TOOLS=ON') + $common + $dependencyOptions)
    Invoke-Checked 'cmake' @('--build', "$BuildRoot/pinyin-libime", '-j', "$Jobs")
    Invoke-Checked 'cmake' @('--install', "$BuildRoot/pinyin-libime")

    if ($DataMode -eq 'Prebuilt') {
        $cache = "$root/build/pinyin-data"
        New-Item -ItemType Directory -Force $cache | Out-Null
        $cachedArchive = "$cache/$($lock.prebuiltData.file)"
        $localArchives = @()
        if ($DataArchive) {
            $DataArchive = (Resolve-Path -LiteralPath $DataArchive).Path
            if ((Get-FileHash -LiteralPath $DataArchive -Algorithm SHA256).Hash -ne $lock.prebuiltData.sha256) {
                throw 'Unexpected prebuilt data archive hash.'
            }
            $localArchives = @($DataArchive)
        } else {
            foreach ($directory in @("$root/build/deps", $cache)) {
                if (Test-Path -LiteralPath $directory -PathType Container) {
                    $localArchives += Get-ChildItem -LiteralPath $directory -Filter 'libime*.pkg.tar.zst' -File |
                        Select-Object -ExpandProperty FullName
                }
            }
        }
        $prebuiltUrls = @($lock.prebuiltData.url)
        if ($lock.prebuiltData.PSObject.Properties['fallbackUrls'] -and $lock.prebuiltData.fallbackUrls) {
            $prebuiltUrls += @($lock.prebuiltData.fallbackUrls)
        }
        Get-VerifiedArchive $prebuiltUrls $cachedArchive $lock.prebuiltData.sha256 $localArchives
        $DataArchive = (Resolve-Path -LiteralPath $cachedArchive).Path
        Push-Location $cache
        try {
            Invoke-Checked 'cmake' @('-E', 'tar', 'xf', $DataArchive, 'usr/share/libime', 'usr/lib/libime')
        } finally { Pop-Location }
        Invoke-Checked 'cmake' @('-E', 'copy_directory', "$cache/usr/share/libime", "$Prefix/share/libime")
        Invoke-Checked 'cmake' @('-E', 'copy_directory', "$cache/usr/lib/libime", "$Prefix/lib/libime")
    }
    Invoke-Checked 'cmake' (@('-S', "$root/plugins/fcitx5-chinese-addons", '-B', "$BuildRoot/pinyin-addons",
        '-DENABLE_GUI=OFF', '-DENABLE_OPENCC=ON', '-DENABLE_CLOUDPINYIN=OFF',
        '-DENABLE_DATA=ON', '-DENABLE_TOOLS=OFF') + $common + $dependencyOptions)
    Invoke-Checked 'cmake' @('--build', "$BuildRoot/pinyin-addons", '-j', "$Jobs")
    Invoke-Checked 'cmake' @('--install', "$BuildRoot/pinyin-addons")

    $openccData = @("$DependencyPrefix/share/opencc", "$sysroot/share/opencc") |
        Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) } |
        Select-Object -First 1
    if (!$openccData) { throw "Missing OpenCC data directory in $sysroot/share/opencc" }
    New-Item -ItemType Directory -Force "$Prefix/share/opencc" | Out-Null
    Copy-Item -Path "$openccData/*" -Destination "$Prefix/share/opencc" -Recurse -Force
    $openccLicense = @("$DependencyPrefix/share/licenses/opencc/LICENSE", "$sysroot/share/licenses/opencc/LICENSE") |
        Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Leaf) } |
        Select-Object -First 1
    if ($openccLicense) {
        New-Item -ItemType Directory -Force "$Prefix/licenses" | Out-Null
        Copy-Item -LiteralPath $openccLicense -Destination "$Prefix/licenses/opencc-LICENSE" -Force
    }

    $pending = [Collections.Generic.Queue[string]]::new()
    $visited = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    Get-ChildItem "$Prefix/bin", "$Prefix/lib/fcitx5" -File | Where-Object Extension -in '.dll', '.exe' |
        ForEach-Object { $pending.Enqueue($_.FullName) }
    while ($pending.Count) {
        $file = $pending.Dequeue()
        if (!$visited.Add($file)) { continue }
        $imports = & "$sysroot/bin/llvm-readobj.exe" --coff-imports $file
        if ($LASTEXITCODE -ne 0) { throw "Cannot read PE imports: $file" }
        foreach ($line in $imports) {
            if ($line -notmatch '^\s+Name: (.+\.dll)$') { continue }
            $name = $matches[1]
            $destination = "$Prefix/bin/$name"
            if (Test-Path $destination) { $pending.Enqueue($destination); continue }
            $source = $runtimeDirectories | ForEach-Object { "$_/$name" } |
                Where-Object { Test-Path $_ } | Select-Object -First 1
            if ($source) {
                Copy-Item -LiteralPath $source -Destination $destination
                $pending.Enqueue($destination)
            } elseif ($name -notmatch '^(api-|ext-)' -and !(Test-Path "$env:SystemRoot/System32/$name")) {
                throw "Unresolved runtime dependency $name in $file"
            }
        }
    }
    foreach ($resource in @('share/libime/sc.dict', 'lib/libime/zh_CN.lm', 'lib/fcitx5/libpinyin.dll',
            'lib/fcitx5/libchttrans.dll', 'share/fcitx5/chttrans/gbks2t.tab',
            'share/opencc/s2t.json', 'share/opencc/t2s.json')) {
        if (!(Test-Path "$Prefix/$resource")) { throw "Missing Pinyin resource: $resource" }
    }
    Write-Host "Pinyin Core is ready: $Prefix/bin/Fcitx5.exe"
} finally {
    $env:PATH = $oldPath
    $env:MSYS2_ROOT = $oldMSYS2Root
    $env:MSYSTEM_PREFIX = $oldMSYSTEMPrefix
}
