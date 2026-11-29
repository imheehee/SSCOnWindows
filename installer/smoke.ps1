param([Parameter(Mandatory)][string]$Setup)
$ErrorActionPreference = 'Stop'
$Setup = (Resolve-Path $Setup).Path
$install = Join-Path $env:RUNNER_TEMP 'SSC install smoke'
$data = Join-Path $env:APPDATA 'A2DPWB'
New-Item -ItemType Directory -Force -Path $data | Out-Null
$sentinel = Join-Path $data ('installer-test-' + [guid]::NewGuid())
Set-Content -LiteralPath $sentinel -Value 'preserve me'
function Invoke-Checked([string]$File, [string]$Arguments) {
    $process = Start-Process -FilePath $File -ArgumentList $Arguments -PassThru
    if (!$process.WaitForExit(120000)) {
        Stop-Process -Id $process.Id -Force
        throw "Installer timed out: $File"
    }
    if ($process.ExitCode -ne 0) { throw "Installer exit code $($process.ExitCode): $File" }
}
try {
    $flags = "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /DIR=`"$install`" /TASKS=autostart,autostart\tray"
    Invoke-Checked $Setup "$flags /LANG=korean"
    $exe = Join-Path $install 'winui\SSCOnWindows.exe'
    $key = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
    $expected = "`"$exe`" --start-in-tray"
    if ((Get-ItemPropertyValue -Path $key -Name SSCOnWindows) -ne $expected) { throw 'Tray startup was not registered' }
    if (!(Test-Path -LiteralPath $exe)) { throw 'WinUI payload missing' }
    Remove-Item -LiteralPath $exe
    Invoke-Checked $Setup "$flags /LANG=english"
    if (!(Test-Path -LiteralPath $exe)) { throw 'Reinstall did not restore the executable' }
    Invoke-Checked (Join-Path $install 'unins000.exe') '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
    if (Test-Path -LiteralPath $exe) { throw 'Uninstall left executable behind' }
    if ((Get-ItemProperty -Path $key).PSObject.Properties['SSCOnWindows']) { throw 'Uninstall left startup registration behind' }
    if ((Get-Content -LiteralPath $sentinel -Raw).Trim() -ne 'preserve me') { throw 'User data changed' }
} finally {
    Remove-Item -LiteralPath $sentinel -ErrorAction SilentlyContinue
}
