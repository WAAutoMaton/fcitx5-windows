[CmdletBinding()]
param(
    [string]$WebRoot = '',
    [string]$OutputHeader = ''
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
if (!$WebRoot) { $WebRoot = Join-Path $repoRoot 'win32/render/web' }
if (!$OutputHeader) { $OutputHeader = Join-Path $repoRoot 'win32/render/webview_page_html.h' }

Push-Location $WebRoot
try {
    if (!(Test-Path -LiteralPath "$WebRoot/node_modules")) {
        & pnpm install --ignore-scripts
        if ($LASTEXITCODE -ne 0) { throw 'pnpm install failed' }
    }
    if (Test-Path -LiteralPath "$WebRoot/dist") { Remove-Item -Recurse -Force "$WebRoot/dist" }
    if (Test-Path -LiteralPath "$WebRoot/.parcel-cache") { Remove-Item -Recurse -Force "$WebRoot/.parcel-cache" }
    & pnpm run build:universal
    if ($LASTEXITCODE -ne 0) { throw 'parcel build:universal failed' }
} finally {
    Pop-Location
}

$htmlBytes = [IO.File]::ReadAllBytes("$WebRoot/dist/index.html")
if ($htmlBytes.Length -lt 10000) {
    throw "Expected self-contained HTML bundle (>10 KB), got $($htmlBytes.Length) bytes."
}
$sb = [System.Text.StringBuilder]::new()
$null = $sb.AppendLine('#pragma once')
$null = $sb.AppendLine('#include <cstddef>')
$null = $sb.AppendLine('#include <cstdint>')
$null = $sb.AppendLine('namespace fcitx::win32::render {')
$null = $sb.Append('inline constexpr uint8_t kWebViewPageHtml[] = {')
for ($i = 0; $i -lt $htmlBytes.Length; $i++) {
    if (($i % 16) -eq 0) { $null = $sb.Append("`n    ") }
    $null = $sb.AppendFormat('0x{0:x2}, ', $htmlBytes[$i])
}
$null = $sb.AppendLine("`n};")
$null = $sb.AppendLine("inline constexpr size_t kWebViewPageHtmlSize = $($htmlBytes.Length);")
$null = $sb.AppendLine('} // namespace fcitx::win32::render')
[IO.File]::WriteAllText($OutputHeader, $sb.ToString(), [System.Text.UTF8Encoding]::new($false))
Write-Output "Generated $OutputHeader ($($htmlBytes.Length) bytes)"
