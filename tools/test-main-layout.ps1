param([Parameter(Mandatory)][string]$AppDir)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class LayoutDpi {
    [DllImport("user32.dll")]
    public static extern uint GetDpiForWindow(IntPtr hwnd);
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
            Where-Object { $_.Current.Name -eq $title -and !$_.Current.IsOffscreen } |
            Select-Object -First 1
        if ($open -and $match) { return $match }
        if (!$open -and !$match) { return }
        Start-Sleep -Milliseconds 250
    }
    throw "Window '$title' did not reach open=$open"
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

$config = Join-Path $AppDir 'Data/settings.json'
$backup = if (Test-Path $config) { [IO.File]::ReadAllBytes($config) }
New-Item -ItemType Directory -Force -Path (Split-Path $config) | Out-Null
$profile = @{language='en'; first_run_done=$true; minimize_to_tray=$false; auto_connect_mode=2; mica_enabled=$false}
$profile | ConvertTo-Json | Set-Content $config -Encoding ascii
try {
    $process = Start-Process (Join-Path $AppDir 'SSCOnWindows.exe') -WorkingDirectory $AppDir -PassThru
    $main = Wait-Window 'SSC On Windows'
    $codec = Require-Control $main 'CodecCombo'
    $devices = Require-Control $main 'DeviceListView'
    foreach ($id in 'ScanButton','ConnectButton','EqualizerButton','SetupButton') {
        $null = Require-Control $main $id
    }
    foreach ($id in 'MacAddressBox','ReconnectLastButton','AdaptiveReprobeButton','EqLogsButton','CloseToTrayCheck') {
        if (Find-Control $main $id) { throw "Control '$id' is still in the main window" }
    }

    $dpi = [LayoutDpi]::GetDpiForWindow($main.Current.NativeWindowHandle)
    if (!$dpi) { throw 'Could not read the main window DPI' }
    $resize = $main.GetCurrentPattern([Windows.Automation.TransformPattern]::Pattern)
    $resize.Resize(1100 * $dpi / 96, 840 * $dpi / 96)
    Start-Sleep -Milliseconds 500
    if ($codec.Current.BoundingRectangle.Left -le $devices.Current.BoundingRectangle.Right) {
        throw 'Wide layout did not place audio controls to the right of the device list'
    }
    $resize.Resize(590 * $dpi / 96, 740 * $dpi / 96)
    Start-Sleep -Milliseconds 500
    $mainRight = $main.Current.BoundingRectangle.Right
    if ($codec.Current.BoundingRectangle.Right -gt $mainRight) { throw 'Audio controls overflow the compact window' }
    Write-Host "Wide and compact layout exercised at $dpi DPI"

    Invoke-Button $main 'SetupButton'
    $settings = Wait-Window 'Setup & Help'
    $general = (Require-Control $settings 'GeneralSettings').GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
    if ($general.Current.ExpandCollapseState.ToString() -ne 'Expanded') { throw 'General settings should start expanded' }
    foreach ($section in 'Appearance','SscEncoderSetup','BluetoothSettings','DiagnosticsSettings','Troubleshooting') {
        $expander = (Require-Control $settings $section).GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
        if ($expander.Current.ExpandCollapseState.ToString() -ne 'Collapsed') { throw "$section should start collapsed" }
    }
    $appearance = (Require-Control $settings 'Appearance').GetCurrentPattern([Windows.Automation.ExpandCollapsePattern]::Pattern)
    $appearance.Expand()
    $mica = (Require-Control $settings 'MicaCheck').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
    $mica.Toggle()
    $settings.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
    Wait-Window 'Setup & Help' $false
    Invoke-Button $main 'SetupButton'
    $settings = Wait-Window 'Setup & Help'
    $mica = (Require-Control $settings 'MicaCheck').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
    if ($mica.Current.ToggleState.ToString() -ne 'On') { throw 'Mica setting was lost on reopening settings' }
    $saved = (Get-Content $config -Raw) -replace '(?m)^(\s*)""\s*:', '$1"default_device":' | ConvertFrom-Json
    if (!$saved.mica_enabled) { throw 'Mica setting was not saved' }
    $settings.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
    Wait-Window 'Setup & Help' $false

    $log = Require-Control $main 'LogToggleButton'
    $scrollItem = [Windows.Automation.ScrollItemPattern]::Pattern
    $pattern = $null
    if ($log.TryGetCurrentPattern($scrollItem, [ref]$pattern)) { $pattern.ScrollIntoView() }
    foreach ($id in 'CopyActivityLog','SaveDiagnosticZipButton','ClearButton') {
        $null = Require-Control $main $id
    }
    $logLabel = $log.Current.Name
    Invoke-Button $main 'LogToggleButton'
    Start-Sleep -Milliseconds 300
    if ($log.Current.Name -eq $logLabel) { throw 'Activity log visibility button did not respond' }
    Invoke-Button $main 'ClearButton'
    Invoke-Button $main 'EqualizerButton'
    $eq = Wait-Window 'SSCOnWindows — Audio EQ'
    $logButton = Require-Control $eq 'EqLogsButton'
    if ($logButton.Current.Name -ne 'EQ logs') { throw 'EQ log action has the wrong caption' }
    $eq.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
    Wait-Window 'SSCOnWindows — Audio EQ' $false
    Write-Host 'Settings groups, Mica persistence, activity log buttons, and moved EQ log button passed'
} finally {
    if ($process -and !$process.HasExited) { Stop-Process -Id $process.Id }
    if ($null -ne $backup) { [IO.File]::WriteAllBytes($config, $backup) }
    else { Remove-Item $config -ErrorAction SilentlyContinue }
}
