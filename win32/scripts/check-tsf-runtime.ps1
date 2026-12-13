[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$DllPath,
    [string]$ReadObjPath = '',
    [ValidateSet('x86', 'x64', 'arm64', 'arm64x')][string]$Architecture = ''
)

$ErrorActionPreference = 'Stop'
$dll = (Resolve-Path -LiteralPath $DllPath -ErrorAction Stop).Path
if ($Architecture) {
    . "$PSScriptRoot/pe-machine.ps1"
    Assert-PeMachine $dll $Architecture
}
if (!$ReadObjPath) {
    $reader = Get-Command llvm-readobj.exe -CommandType Application -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($reader) { $ReadObjPath = $reader.Source }
    else { $ReadObjPath = Join-Path $env:ProgramFiles 'LLVM/bin/llvm-readobj.exe' }
}
$output = & $ReadObjPath --coff-imports $dll
if ($LASTEXITCODE -ne 0) { throw "PE import inspection failed for '$dll' ($LASTEXITCODE)." }
if (!($output -match '^Format: COFF-')) { throw "Expected a COFF PE image: '$dll'." }

# llvm-readobj emits both Import and DelayImport records with this option.
$imports = @($output | ForEach-Object {
    if ($_ -match '^\s+Name: (.+\.dll)\s*$') { $matches[1].Trim() }
})
if (!$imports.Count) { throw "No DLL imports were found in '$dll'." }
$forbidden = @($imports | Where-Object {
    $_ -match '^(msvcp140.*|vcruntime140.*|ucrtbase[d]?|api-ms-win-crt-.*)\.dll$'
})
if ($forbidden.Count) {
    throw "TSF must use static CRT; '$dll' imports: $($forbidden -join ', ')."
}
if ($Architecture -ieq 'arm64x') {
    $loadConfig = & $ReadObjPath --coff-load-config $dll
    if ($LASTEXITCODE -ne 0 -or !($loadConfig -match '^\s*Arm64X\s*\[')) {
        throw "ARM64X load-config inspection failed for '$dll'."
    }
    if ([IO.Path]::GetExtension($dll) -ieq '.dll') {
        $exports = & $ReadObjPath --coff-exports $dll
        if ($LASTEXITCODE -ne 0) { throw "PE export inspection failed for '$dll' ($LASTEXITCODE)." }
        foreach ($symbol in @('DllGetClassObject', 'DllCanUnloadNow', 'DllRegisterServer', 'DllUnregisterServer')) {
            if (!($exports -match "^\s*Name:\s+$symbol\s*$")) {
                throw "ARM64X TSF DLL '$dll' is missing COM export: $symbol"
            }
        }
    }
}
Write-Output "PASS: '$dll' has no dynamic MSVC/UCRT imports (including delay imports)."
