param([Parameter(Mandatory)][string]$PortableDir, [string]$EvidenceDir)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
$exe = Join-Path $PortableDir 'SSCOnWindows.exe'
$startedAt = Get-Date
$process = Start-Process $exe -ArgumentList '--show-eq' -WorkingDirectory $PortableDir -PassThru
$ae = [Windows.Automation.AutomationElement]
$scope = [Windows.Automation.TreeScope]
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
    for ($cycle = 1; $cycle -le 20; $cycle++) {
        $window = Wait-Window $true
        $condition = [Windows.Automation.PropertyCondition]::new($ae::AutomationIdProperty, 'EqBand5')
        $slider = $null
        for ($attempt = 0; $attempt -lt 30 -and !$slider; $attempt++) {
            if ($process.HasExited) { throw "EQ process exited while waiting for controls, code $($process.ExitCode)" }
            $slider = $window.FindFirst($scope::Descendants, $condition)
            if (!$slider) { Start-Sleep -Milliseconds 200 }
        }
        if (!$slider) { throw 'EQ window exists but slider did not appear in the accessibility tree' }
        $range = $slider.GetCurrentPattern([Windows.Automation.RangeValuePattern]::Pattern)
        $value = if ($cycle % 2) { 4.0 } else { -4.0 }
        $range.SetValue($value)
        if ($range.Current.Value -ne $value) { throw 'EQ slider value did not change' }
        Start-Sleep -Milliseconds 250
        $window.GetCurrentPattern([Windows.Automation.WindowPattern]::Pattern).Close()
        Wait-Window $false
        if ($cycle -lt 20) {
            $secondary = Start-Process $exe -ArgumentList '--show-eq' -WorkingDirectory $PortableDir -PassThru
            if (!$secondary.WaitForExit(15000)) { throw 'Second process did not forward EQ activation' }
        }
        Write-Host "EQ window cycle $cycle passed"
    }
    $diagnostics = Join-Path $PortableDir 'Data/logs/eq-diagnostics.log'
    $trace = Get-Content $diagnostics -Raw
    if ([regex]::Matches($trace, 'EQ activated').Count -lt 20 -or $trace -match 'XAML unhandled|EQ open or teardown|code=0x') {
        throw 'Unhealthy EQ diagnostics'
    }
} finally {
    if (!$process.HasExited) { Stop-Process -Id $process.Id }
    New-Item -ItemType Directory -Force -Path $EvidenceDir | Out-Null
    $logs = Join-Path $PortableDir 'Data/logs'
    if (Test-Path $logs) { Copy-Item "$logs/*" $EvidenceDir -ErrorAction SilentlyContinue }
    Get-WinEvent -FilterHashtable @{ LogName='Application'; StartTime=$startedAt; Id=1000,1001,1026 } -ErrorAction SilentlyContinue |
        Where-Object Message -Match 'SSCOnWindows' | Format-List TimeCreated, Id, Message |
        Out-String | Set-Content (Join-Path $EvidenceDir 'application-events.txt')
}
