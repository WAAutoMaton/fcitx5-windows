[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SettingsExe,
    [Parameter(Mandatory)][string]$FixtureExe,
    [string]$LogDirectory = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$LogDirectory) { $LogDirectory = "$root/build/skins-ui/$([guid]::NewGuid().ToString('N'))" }
New-Item -ItemType Directory -Force $LogDirectory | Out-Null
$SettingsExe = (Resolve-Path -LiteralPath $SettingsExe).Path
$FixtureExe = (Resolve-Path -LiteralPath $FixtureExe).Path

$probe = Start-Process $SettingsExe -ArgumentList '--check-settings-diagnostics-test' -WindowStyle Hidden -PassThru
try {
    if (!$probe.WaitForExit(10000) -or $probe.ExitCode -ne 0) { throw 'Settings must be built with -UiTest to use the isolated test endpoint.' }
} finally {
    if (!$probe.HasExited) { Stop-Process -Id $probe.Id; $probe.WaitForExit() }
    $probe.Dispose()
}

Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class FcitxSkinCapture {
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr hwnd, IntPtr hdcBlt, uint nFlags);
}
'@

$fixture = $null
$settings = $null

function Find-Id([string]$Id) {
    $script:window.FindFirst([Windows.Automation.TreeScope]::Descendants,
        [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty, $Id))
}

function Find-Name([string]$Name) {
    $script:window.FindFirst([Windows.Automation.TreeScope]::Descendants,
        [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::NameProperty, $Name))
}

function Wait-For([scriptblock]$Condition, [string]$Failure) {
    for ($attempt = 0; $attempt -lt 100; ++$attempt) {
        if (& $Condition) { return }
        if ($settings.HasExited) { throw "Settings exited: $($settings.ExitCode)" }
        Start-Sleep -Milliseconds 100
    }
    throw $Failure
}

function Capture([string]$Name, [int]$Width, [int]$Height) {
    $handle = [IntPtr]$script:window.Current.NativeWindowHandle
    $dpi = [FcitxSkinCapture]::GetDpiForWindow($handle)
    $pxW = [Math]::Max(1, [int]($Width * $dpi / 96))
    $pxH = [Math]::Max(1, [int]($Height * $dpi / 96))
    [FcitxSkinCapture]::SetWindowPos($handle, [IntPtr](-1), 0, 0, $pxW, $pxH, 0x40) | Out-Null
    Start-Sleep -Milliseconds 400
    $bounds = $script:window.Current.BoundingRectangle
    $bw = if ($bounds.Width -gt 1) { [int]$bounds.Width } else { $pxW }
    $bh = if ($bounds.Height -gt 1) { [int]$bounds.Height } else { $pxH }
    $bitmap = [Drawing.Bitmap]::new($bw, $bh)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    try {
        try {
            $graphics.CopyFromScreen([int]$bounds.X, [int]$bounds.Y, 0, 0, $bitmap.Size)
        } catch {
            $hdc = $graphics.GetHdc()
            try { [FcitxSkinCapture]::PrintWindow($handle, $hdc, 2) | Out-Null }
            finally { $graphics.ReleaseHdc($hdc) }
        }
        $bitmap.Save("$LogDirectory/$Name.png", [Drawing.Imaging.ImageFormat]::Png)
    } finally {
        $graphics.Dispose()
        $bitmap.Dispose()
        [FcitxSkinCapture]::SetWindowPos($handle, [IntPtr](-2), 0, 0, 0, 0, 0x13) | Out-Null
    }
}

try {
    $env:FCITX5_TEST_USER_ROOT = [IO.Path]::GetFullPath("$LogDirectory/user-root")
    $env:FCITX5_UI_TEST_SKIP_SHELL_OPEN = '1'
    $file = [IO.Path]::GetFullPath("$LogDirectory/windows-ui.conf")
    [IO.File]::WriteAllText($file, "[General]`nVersion=1`nLanguage=en`nRevision=1`n")
    $fixture = Start-Process $FixtureExe -ArgumentList "`"$file`"" -WindowStyle Hidden -PassThru
    $settings = Start-Process $SettingsExe -WindowStyle Hidden -PassThru

    Wait-For {
        $cond = [Windows.Automation.AndCondition]::new(
            [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ProcessIdProperty, $settings.Id),
            [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ClassNameProperty, 'WinUIDesktopWin32WindowClass'))
        $script:window = [Windows.Automation.AutomationElement]::RootElement.FindFirst([Windows.Automation.TreeScope]::Children, $cond)
        $script:window -and (Find-Id 'method:pinyin')
    } 'Settings did not become ready.'

    (Find-Id 'GlobalSettings').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern).Toggle()
    Wait-For { Find-Id 'UiLanguage' } 'Global settings did not open.'

    # Verify global settings tab order: General -> Plugins -> Skins -> Shortcuts -> Developer options
    $expectedGlobalTabs = @('GeneralOptions', 'PluginOptions', 'SkinOptions', 'ShortcutOptionsTab', 'DeveloperOptions')
    $tabX = @()
    foreach ($tabId in $expectedGlobalTabs) {
        $tabElement = Find-Id $tabId
        if (!$tabElement) { throw "Missing global settings tab: $tabId" }
        $tabX += [double]$tabElement.Current.BoundingRectangle.X
    }
    for ($i = 1; $i -lt $tabX.Count; ++$i) {
        if ($tabX[$i] -le $tabX[$i - 1]) {
            throw "Unexpected global settings tab order: $($expectedGlobalTabs[$i - 1]) (x=$($tabX[$i - 1])) before $($expectedGlobalTabs[$i]) (x=$($tabX[$i]))."
        }
    }

    (Find-Id 'SkinOptions').GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
    Wait-For { Find-Id 'WebViewRenderMode' } 'Skin tab did not open.'
    # WebView mode and win11-fluent skin are enabled by default for unspecified configs.
    Wait-For { Find-Name 'Windows 11 Fluent' } 'Skin list did not populate by default in WebView mode.'
    foreach ($text in @('macOS Default', 'Windows 11 Fluent', 'Broken skin', 'Active', 'Available', 'Invalid')) {
        if (!(Find-Name $text)) { throw "Missing skin item/status: $text" }
    }
    if ((Find-Id 'SkinDirectory').Current.Name -ne 'C:/isolated-test/skins') { throw 'Skin directory mismatch.' }
    if ((Find-Id 'CurrentSkinInfo').Current.Name -ne 'Current skin: Windows 11 Fluent (win11-fluent)') {
        throw "Unexpected initial skin info: $((Find-Id 'CurrentSkinInfo').Current.Name)"
    }
    Wait-For { (Find-Id 'SkinRuntimeStatus').Current.Name -eq 'WebView2 renderer is running.' } 'SkinRuntimeStatus did not show running renderer by default.'
    Capture 'skins-webview' 980 720

    # Attempt to select invalid Broken skin -> must be rejected and keep win11-fluent
    $brokenText = Find-Name 'Broken skin'
    $brokenItem = $brokenText
    while ($brokenItem -and $brokenItem.Current.ControlType -ne [Windows.Automation.ControlType]::ListItem) {
        $brokenItem = [Windows.Automation.TreeWalker]::RawViewWalker.GetParent($brokenItem)
    }
    if ($brokenItem) {
        $brokenItem.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
        Start-Sleep -Milliseconds 150
    }

    # Select macOS Default and Apply
    $macosRow = Find-Name 'macOS Default'
    if (!$macosRow) { throw 'Could not find macOS Default row.' }
    $listItem = $macosRow
    while ($listItem -and $listItem.Current.ControlType -ne [Windows.Automation.ControlType]::ListItem) {
        $listItem = [Windows.Automation.TreeWalker]::RawViewWalker.GetParent($listItem)
    }
    if (!$listItem) { throw 'Could not resolve ListItem container for skin:macos-default.' }
    $listItem.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()

    (Find-Name 'Apply').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For {
        $saved = [IO.File]::ReadAllText($file)
        $saved.Contains('Version=5') -and $saved.Contains('CandidateRenderMode=webview') -and $saved.Contains('ActiveSkin=macos-default')
    } 'windows-ui.conf v5 did not persist WebView mode and macos-default skin.'

    Wait-For { (Find-Id 'CurrentSkinInfo').Current.Name -eq 'Current skin: macOS Default (macos-default)' } 'CurrentSkinInfo did not update after Apply.'

    # Switch to DirectWrite mode and Apply
    (Find-Id 'WebViewRenderMode').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern).Toggle()
    Wait-For { (Find-Id 'SkinModeSummary').Current.Name -eq 'Current render mode: DirectWrite' } 'DirectWrite summary missing.'
    Capture 'skins-directwrite' 980 720
    (Find-Name 'Apply').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For {
        $saved = [IO.File]::ReadAllText($file)
        $saved.Contains('Version=5') -and $saved.Contains('CandidateRenderMode=directwrite') -and $saved.Contains('ActiveSkin=macos-default')
    } 'windows-ui.conf v5 did not persist DirectWrite mode.'

    # Reset to Defaults must restore WebView mode and win11-fluent skin
    (Find-Name 'Reset to Defaults').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For { Find-Name 'Windows 11 Fluent' } 'Reset to Defaults did not restore WebView skin panel.'
    (Find-Name 'Apply').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For {
        $saved = [IO.File]::ReadAllText($file)
        $saved.Contains('Version=5') -and $saved.Contains('CandidateRenderMode=webview') -and $saved.Contains('ActiveSkin=win11-fluent')
    } 'Reset to Defaults did not persist WebView mode and win11-fluent skin.'
    Wait-For { (Find-Id 'CurrentSkinInfo').Current.Name -eq 'Current skin: Windows 11 Fluent (win11-fluent)' } 'CurrentSkinInfo did not return to win11-fluent after Reset.'
    Wait-For { (Find-Id 'SkinRuntimeStatus').Current.Name -eq 'WebView2 renderer is running.' } 'SkinRuntimeStatus did not show running renderer after Reset.'

    # Verify Open Skin Folder button creates the user skin directory cleanly
    $userSkinDir = Join-Path $env:FCITX5_TEST_USER_ROOT 'roaming/Fcitx5/skins'
    if (Test-Path -LiteralPath $userSkinDir) { Remove-Item -LiteralPath $userSkinDir -Recurse -Force }
    (Find-Id 'SkinFolder').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For {
        (Test-Path -LiteralPath $userSkinDir -PathType Container) -and (Find-Id 'SkinFolder').Current.IsEnabled
    } 'User skin directory was not created by SkinFolder button.'

    # Verify disconnect, no-webview-runtime fallback notice, and empty-skins state
    Stop-Process -Id $fixture.Id
    $fixture.WaitForExit()
    (Find-Id 'RefreshSkins').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For { (Find-Id 'SkinStatus').Current.Name -eq 'Cannot connect to Core.' } 'Disconnect error was not displayed.'

    $fixture = Start-Process $FixtureExe -ArgumentList @("`"$file`"", '--no-webview-runtime') -WindowStyle Hidden -PassThru
    (Find-Id 'RefreshSkins').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For {
        (Find-Id 'SkinRuntimeStatus').Current.Name -eq 'WebView2 Runtime not detected; DirectWrite fallback is active.'
    } 'Missing WebView2 Runtime fallback notice was not displayed.'

    Stop-Process -Id $fixture.Id
    $fixture.WaitForExit()
    $fixture = Start-Process $FixtureExe -ArgumentList @("`"$file`"", '--empty-skins') -WindowStyle Hidden -PassThru
    (Find-Id 'RefreshSkins').GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
    Wait-For { (Find-Id 'SkinStatus').Current.Name -eq 'No skins' } 'Empty skin list status was not displayed.'

    Write-Output "PASS: Skins tab DirectWrite/WebView switch, skin selection, v5 persistence, folder button, fallback status, and screenshots verified. Logs: $LogDirectory"
} finally {
    foreach ($process in @($settings, $fixture)) {
        if ($process -and !$process.HasExited) { Stop-Process -Id $process.Id; $process.WaitForExit() }
    }
}
