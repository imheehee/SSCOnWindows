param(
    [Parameter(Mandatory)][string]$AppDir,
    [Parameter(Mandatory)][string]$EvidenceDir,
    [int]$Cycles = 20,
    [switch]$Installed
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
$exe = Join-Path $AppDir 'SSCOnWindows.exe'
$configDir = if ($Installed) { Join-Path $env:APPDATA 'A2DPWB' } else { Join-Path $AppDir 'Data' }
$logs = if ($Installed) { $configDir } else { Join-Path $configDir 'logs' }
$expectedMode = if ($Installed) { 0 } else { 1 }
$settingsPath = Join-Path $configDir 'settings.json'
New-Item -ItemType Directory -Force -Path $configDir | Out-Null
$legacy = @{
    language = 'en'
    first_run_done = $true
    device_equalizers = @{ '' = @(1,-6,6,5,2,0,0,0,0,0,0,0) }
    equalizer_presets = @{ 'Saved bass' = @(1,-8,6,5,2,0,0,0,0,0,0,0) }
}
if ($Installed) {
    $legacy.equalizer_protection = 0
    $legacy.equalizer_protection_confirmed = $true
}
$legacy | ConvertTo-Json -Depth 5 | Set-Content $settingsPath -Encoding ascii
$startedAt = Get-Date
$process = Start-Process $exe -ArgumentList '--show-eq' -WorkingDirectory $AppDir -PassThru
$ae = [Windows.Automation.AutomationElement]
$scope = [Windows.Automation.TreeScope]
function Find-Control($window, [string]$Id) {
    $condition = [Windows.Automation.PropertyCondition]::new($ae::AutomationIdProperty, $Id)
    return $window.FindFirst($scope::Descendants, $condition)
}
function Find-Window {
    foreach ($window in $ae::RootElement.FindAll($scope::Children, [Windows.Automation.Condition]::TrueCondition)) {
        if ($window.Current.ProcessId -eq $process.Id -and $window.Current.Name -match 'Audio EQ|오디오 EQ') {
            return $window
        }
    }
}
function Wait-Window([bool]$Open) {
    for ($i = 0; $i -lt 50; $i++) {
        if ($process.HasExited) { throw "SSCOnWindows exited unexpectedly, code $($process.ExitCode)" }
        $window = Find-Window
        if ($Open -and $window) { return $window }
        if (!$Open -and !$window) { return }
        Start-Sleep -Milliseconds 200
    }
    throw "Timed out waiting for EQ window open=$Open"
}
try {
    for ($cycle = 1; $cycle -le $Cycles; $cycle++) {
        $window = Wait-Window $true
        $slider = $null
        for ($attempt = 0; $attempt -lt 30 -and !$slider; $attempt++) {
            if ($process.HasExited) { throw "EQ process exited while waiting for controls, code $($process.ExitCode)" }
            $slider = Find-Control $window 'EqBand5'
            if (!$slider) { Start-Sleep -Milliseconds 200 }
        }
        if (!$slider) { throw 'EQ window exists but slider did not appear in the accessibility tree' }
        $range = $slider.GetCurrentPattern([Windows.Automation.RangeValuePattern]::Pattern)
        $value = if ($cycle % 2) { 4.0 } else { -4.0 }
        $range.SetValue($value)
        if ($range.Current.Value -ne $value) { throw 'EQ slider value did not change' }
        if ($cycle -eq 1) {
            $toggle = Find-Control $window 'EqEnabled'
            if (!$toggle) { throw 'The unpaired software EQ toggle was not exposed' }
            $togglePattern = $toggle.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
            $before = $togglePattern.Current.ToggleState
            $togglePattern.Toggle()
            if ($togglePattern.Current.ToggleState -eq $before) { throw 'EQ toggle did not change' }
            foreach ($band in 0..10) {
                $control = Find-Control $window "EqBand$band"
                if (!$control) { throw "Band $band missing" }
                $bandRange = $control.GetCurrentPattern([Windows.Automation.RangeValuePattern]::Pattern)
                $bandRange.SetValue(3.0)
                if ($bandRange.Current.Value -ne 3.0) { throw "Band $band did not change" }
            }
            $togglePattern.Toggle()
            Write-Host 'EQ on/off, all 10 bands and preamp passed'
            $softwareTab = Find-Control $window 'EqSoftwareTab'
            $budsTab = Find-Control $window 'EqBudsTab'
            if ($budsTab.Current.BoundingRectangle.Left -ge $softwareTab.Current.BoundingRectangle.Left) {
                throw 'Buds tab is not first'
            }
            if (!$softwareTab.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Current.IsSelected) {
                throw 'Software EQ did not open initially with no Buds connected'
            }
            foreach ($repeat in 1..3) {
                $budsTab.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
                if (!(Find-Control $window 'EqBand5')) { throw 'Right EQ panel disappeared on Buds tab' }
                $softwareTab.GetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern).Select()
            }
            Write-Host 'Software EQ / Buds tab switch passed three times'
            $expectedPreamp = @(0,0,0,0,0,0,0,0,0,0,0,0,0)
            $expectedLow = @(0,2,6,1,1,-1,0,-2,2,3,1,2,2)
            $preamps = (Find-Control $window 'EqBand0').GetCurrentPattern([Windows.Automation.RangeValuePattern]::Pattern)
            $lows = (Find-Control $window 'EqBand1').GetCurrentPattern([Windows.Automation.RangeValuePattern]::Pattern)
            for ($p = 0; $p -lt $expectedPreamp.Count; $p++) {
                $tile = Find-Control $window "EqPreset$p"
                if (!$tile) { throw "Factory preset tile $p missing" }
                $selected = $tile.GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
                $selected.Toggle()
                if ($preamps.Current.Value -ne $expectedPreamp[$p] -or $lows.Current.Value -ne $expectedLow[$p]) {
                    throw "Preset $p did not synchronize preamp and low band"
                }
            }
            $lows.SetValue(-9)
            $custom = (Find-Control $window 'EqPreset13').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
            if ($custom.Current.ToggleState -ne [Windows.Automation.ToggleState]::On) {
                throw 'Manual adjustment did not select Custom'
            }
            Write-Host 'All 13 factory presets and the manual Custom transition passed'
        }
        Start-Sleep -Milliseconds 250
        $window.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
        Wait-Window $false
        if ($cycle -eq 1) {
            $settings = (Get-Content $settingsPath -Raw) -replace '(?m)^(\s*)""\s*:', '$1"default_device":' | ConvertFrom-Json
            if ($settings.equalizer_protection -ne $expectedMode -or !$settings.equalizer_protection_confirmed) {
                throw 'Upgrade or preset selection did not preserve the expected protection mode'
            }
            if ($settings.equalizer_presets.'Saved bass'[1] -ne -8) {
                throw 'Upgrade changed the saved preset preamp'
            }
            Write-Host "First tab order, disconnected selection, and protection migration to mode $expectedMode passed"
        }
        if ($cycle -lt $Cycles) {
            $secondary = Start-Process $exe -ArgumentList '--show-eq' -WorkingDirectory $AppDir -PassThru
            if (!$secondary.WaitForExit(15000)) { throw 'Second process did not forward EQ activation' }
        }
        Write-Host "EQ window cycle $cycle passed"
    }
    $diagnostics = Join-Path $logs 'eq-diagnostics.log'
    $trace = Get-Content $diagnostics -Raw
    if ([regex]::Matches($trace, 'EQ activated').Count -lt $Cycles -or $trace -match 'XAML unhandled|EQ open or teardown|code=0x') {
        throw 'Unhealthy EQ diagnostics'
    }
} finally {
    if (!$process.HasExited) { Stop-Process -Id $process.Id }
    New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
    if (Test-Path $logs) { Copy-Item "$logs/*.log" $EvidenceDir -ErrorAction SilentlyContinue }
    Get-WinEvent -FilterHashtable @{ LogName='Application'; StartTime=$startedAt; Id=1000,1001,1026 } -ErrorAction SilentlyContinue |
        Where-Object Message -Match 'SSCOnWindows' | Format-List TimeCreated, Id, Message |
        Out-String | Set-Content (Join-Path $EvidenceDir 'application-events.txt')
}
