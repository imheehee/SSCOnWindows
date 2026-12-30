param([Parameter(Mandatory)][string]$AppDir)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class LayoutDpi {
    [DllImport("user32.dll")]
    public static extern uint GetDpiForWindow(IntPtr hwnd);
    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hwnd);
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessage(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")]
    public static extern bool SetCursorPos(int x, int y);
    [DllImport("user32.dll")]
    public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extraInfo);
}
'@
$ae = [Windows.Automation.AutomationElement]
$scope = [Windows.Automation.TreeScope]

function Find-Control($window, [string]$id) {
    $condition = [Windows.Automation.PropertyCondition]::new($ae::AutomationIdProperty, $id)
    $window.FindFirst($scope::Descendants, $condition)
}

function Wait-Window([string]$title, [bool]$open = $true) {
    $condition = [Windows.Automation.PropertyCondition]::new($ae::ProcessIdProperty, $process.Id)
    for ($attempt = 0; $attempt -lt 80; $attempt++) {
        if ($process.HasExited) { throw "Application exited with code $($process.ExitCode)" }
        $match = $ae::RootElement.FindAll($scope::Children, $condition) |
            Where-Object {
                $_.Current.Name -match $title -and [LayoutDpi]::IsWindowVisible([IntPtr]$_.Current.NativeWindowHandle)
            } |
            Select-Object -First 1
        if ($open -and $match) { return $match }
        if (!$open -and !$match) { return }
        Start-Sleep -Milliseconds 250
    }
    $names = @($ae::RootElement.FindAll($scope::Children, $condition) | ForEach-Object { $_.Current.Name })
    throw "Window '$title' did not reach open=$open. Found process windows: $($names -join ' | ')"
}

function Require-Control($window, [string]$id) {
    for ($attempt = 0; $attempt -lt 40; $attempt++) {
        $control = Find-Control $window $id
        if ($control) { return $control }
        Start-Sleep -Milliseconds 125
    }
    throw "Missing control '$id'"
}

function Invoke-Button($window, [string]$id) {
    (Require-Control $window $id).GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
}

function Click-Control($window, [string]$id) {
    $button = Require-Control $window $id
    [LayoutDpi]::SetForegroundWindow([IntPtr]$window.Current.NativeWindowHandle) | Out-Null
    Start-Sleep -Milliseconds 200
    $rect = $button.Current.BoundingRectangle
    if ($rect.IsEmpty -or $button.Current.IsOffscreen) { throw "Control '$id' is outside the visible window" }
    [LayoutDpi]::SetCursorPos([int]($rect.Left + $rect.Width / 2), [int]($rect.Top + $rect.Height / 2)) | Out-Null
    [LayoutDpi]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero)
    [LayoutDpi]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero)
}

$config = Join-Path $AppDir 'Data/settings.json'
$backup = if (Test-Path $config) { [IO.File]::ReadAllBytes($config) }
$savedDevices = Join-Path $AppDir 'Data/devices.txt'
$deviceBackup = if (Test-Path $savedDevices) { [IO.File]::ReadAllBytes($savedDevices) }
New-Item -ItemType Directory -Force -Path (Split-Path $config) | Out-Null
$profile = @{language='en'; first_run_done=$true; minimize_to_tray=$false; auto_connect_mode=2; mica_enabled=$false}
$profile.device_audio = @{
    '02:00:00:00:00:01' = @(0, 0, 44100, 32, 0, 192)
    '02:00:00:00:00:02' = @(1, 0, 48000, 16, 0, 0)
}
$profile | ConvertTo-Json -Depth 4 | Set-Content $config -Encoding ascii
@('02:00:00:00:00:01|Test Buds Pro', '02:00:00:00:00:02|Test AirPods Pro 2') |
    Set-Content $savedDevices -Encoding ascii
try {
    $process = Start-Process (Join-Path $AppDir 'SSCOnWindows.exe') -WorkingDirectory $AppDir -PassThru
    $main = Wait-Window 'SSC On Windows'
    $hwnd = [IntPtr]$main.Current.NativeWindowHandle
    foreach ($kind in 0, 1) {
        $icon = [LayoutDpi]::SendMessage($hwnd, 0x007F, [IntPtr]$kind, [IntPtr]::Zero)
        if ($icon -eq [IntPtr]::Zero) { throw "WinUI window is missing icon kind $kind" }
    }
    Write-Host 'WinUI window has both embedded icon sizes'
    $codec = Require-Control $main 'CodecCombo'
    $devices = Require-Control $main 'DeviceListView'
    foreach ($id in 'ScanButton','ConnectButton','ReconnectLastButton','EqualizerButton','SetupButton') {
        $null = Require-Control $main $id
    }
    foreach ($id in 'MacAddressBox','ThemeCombo','AdaptiveReprobeButton','EqLogsButton','CloseToTrayCheck') {
        if (Find-Control $main $id) { throw "Control '$id' is still in the main window" }
    }

    $primary = Require-Control $main 'ConnectButton'
    if ($primary.Current.Name -ne 'Scan Devices') { throw 'Primary action should start in scan mode' }

    $dpi = [LayoutDpi]::GetDpiForWindow($main.Current.NativeWindowHandle)
    if (!$dpi) { throw 'Could not read the main window DPI' }
    $resize = $main.GetCurrentPattern([Windows.Automation.TransformPattern]::Pattern)
    $resize.Resize(1100 * $dpi / 96, 840 * $dpi / 96)
    Start-Sleep -Milliseconds 500
    if ($codec.Current.BoundingRectangle.Left -le $devices.Current.BoundingRectangle.Right) {
        throw 'Wide layout did not place audio controls to the right of the device list'
    }
    $title = Require-Control $main 'DeviceListTitle'
    $rowType = [Windows.Automation.PropertyCondition]::new($ae::ControlTypeProperty, [Windows.Automation.ControlType]::ListItem)
    $rows = $devices.FindAll($scope::Descendants, $rowType)
    if ($rows.Count -lt 2) { throw 'Registered device fixtures were not loaded' }
    $gap = $rows[0].Current.BoundingRectangle.Top - $title.Current.BoundingRectangle.Bottom
    if ($gap -lt 0 -or $gap -gt (32 * $dpi / 96)) { throw "Device list is not immediately below its title: gap=$gap" }
    $codecChoice = $codec.GetCurrentPattern([Windows.Automation.SelectionPattern]::Pattern)
    for ($index = 0; $index -lt 2; $index++) {
        $rows[$index].GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
        $expected = @('SSC', 'AAC')[$index]
        for ($attempt = 0; $attempt -lt 20; $attempt++) {
            if (($codecChoice.Current.GetSelection() | Select-Object -First 1).Current.Name -eq $expected) { break }
            Start-Sleep -Milliseconds 100
        }
        if (($codecChoice.Current.GetSelection() | Select-Object -First 1).Current.Name -ne $expected) {
            throw "Selecting registered device $index did not load its saved codec $expected"
        }
    }
    if ($primary.Current.Name -ne 'Connect') { throw 'Primary action should offer to connect after selecting a device' }
    $mainWindow = $main.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern)
    foreach ($state in [Windows.Automation.WindowVisualState]::Maximized, [Windows.Automation.WindowVisualState]::Normal) {
        $mainWindow.SetWindowVisualState($state)
        Start-Sleep -Milliseconds 500
        $gap = $rows[0].Current.BoundingRectangle.Top - $title.Current.BoundingRectangle.Bottom
        if ($gap -lt 0 -or $gap -gt (32 * $dpi / 96)) { throw "Device list top alignment changed after $state" }
    }
    Write-Host 'Device list top alignment on maximize/restore and saved SSC/AAC profile switching passed'

    $resize.Resize(590 * $dpi / 96, 740 * $dpi / 96)
    Start-Sleep -Milliseconds 500
    $mainRight = $main.Current.BoundingRectangle.Right
    if ($codec.Current.BoundingRectangle.Right -gt $mainRight) { throw 'Audio controls overflow the compact window' }
    Write-Host "Wide and compact layout exercised at $dpi DPI"

    $resize.Resize(1100 * $dpi / 96, 840 * $dpi / 96)
    Click-Control $main 'SetupButton'
    $settings = Wait-Window 'Setup.*Help|설정 및 도움말'
    $general = (Require-Control $settings 'GeneralSettings').GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
    if ($general.Current.ExpandCollapseState.ToString() -ne 'Expanded') { throw 'General settings should start expanded' }
    foreach ($section in 'Appearance','SscEncoderSetup','BluetoothSettings','DiagnosticsSettings','Troubleshooting') {
        $expander = (Require-Control $settings $section).GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
        if ($expander.Current.ExpandCollapseState.ToString() -ne 'Collapsed') { throw "$section should start collapsed" }
    }
    $appearance = (Require-Control $settings 'Appearance').GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
    $appearance.Expand()
    $null = Require-Control $settings 'ThemeCombo'
    $mica = (Require-Control $settings 'MicaCheck').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
    Click-Control $settings 'MicaCheck'
    for ($attempt = 0; $attempt -lt 40 -and $mica.Current.ToggleState.ToString() -ne 'On'; $attempt++) {
        Start-Sleep -Milliseconds 125
    }
    if ($mica.Current.ToggleState.ToString() -ne 'On') { throw 'Mica checkbox did not accept a click' }
    $saved = (Get-Content $config -Raw) -replace '(?m)^(\s*)""\s*:', '$1"default_device":' | ConvertFrom-Json
    if (!$saved.mica_enabled) { throw 'Mica setting was not saved' }
    $settings.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
    Wait-Window 'Setup.*Help|설정 및 도움말' $false
    Click-Control $main 'SetupButton'
    $settings = Wait-Window 'Setup.*Help|설정 및 도움말'
    $appearance = (Require-Control $settings 'Appearance').GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
    $appearance.Expand()
    $mica = (Require-Control $settings 'MicaCheck').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
    if ($mica.Current.ToggleState.ToString() -ne 'On') { throw 'Mica setting was lost on reopening settings' }
    $settings.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
    Wait-Window 'Setup.*Help|설정 및 도움말' $false

    $log = Require-Control $main 'LogToggleButton'
    $scrollItem = [Windows.Automation.ScrollItemPattern]::Pattern
    $pattern = $null
    if ($log.TryGetCurrentPattern($scrollItem, [ref]$pattern)) { $pattern.ScrollIntoView() }
    foreach ($id in 'CopyActivityLog','SaveDiagnosticZipButton','ClearButton') {
        $null = Require-Control $main $id
    }
    $logLabel = $log.Current.Name
    Invoke-Button $main 'LogToggleButton'
    for ($attempt = 0; $attempt -lt 40 -and $log.Current.Name -eq $logLabel; $attempt++) {
        Start-Sleep -Milliseconds 125
    }
    if ($log.Current.Name -eq $logLabel) { throw 'Activity log visibility button did not respond' }
    Invoke-Button $main 'ClearButton'
    Click-Control $main 'EqualizerButton'
    $eq = Wait-Window 'Audio EQ|오디오 EQ'
    $logButton = Require-Control $eq 'EqLogsButton'
    if ($logButton.Current.Name -ne 'EQ logs') { throw 'EQ log action has the wrong caption' }
    $eq.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
    Wait-Window 'Audio EQ|오디오 EQ' $false
    Write-Host 'Settings groups, Mica persistence, activity log buttons, and moved EQ log button passed'
} catch {
    $trace = Join-Path $AppDir 'Data/logs/eq-diagnostics.log'
    if (Test-Path $trace) { Get-Content $trace -Tail 24 | Write-Host }
    throw
} finally {
    if ($process -and !$process.HasExited) { Stop-Process -Id $process.Id }
    if ($null -ne $backup) { [IO.File]::WriteAllBytes($config, $backup) }
    else { Remove-Item $config -ErrorAction SilentlyContinue }
    if ($null -ne $deviceBackup) { [IO.File]::WriteAllBytes($savedDevices, $deviceBackup) }
    else { Remove-Item $savedDevices -ErrorAction SilentlyContinue }
}
