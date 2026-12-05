param([Parameter(Mandatory)][string]$Setup)
$ErrorActionPreference = 'Stop'
$Setup = (Resolve-Path $Setup).Path
$install = Join-Path $env:RUNNER_TEMP 'SSC install smoke'
$data = Join-Path $env:APPDATA 'A2DPWB'
New-Item -ItemType Directory -Force -Path $data | Out-Null
$fixtures = @{
    'settings.json' = '{"language":"ko","last_device_mac":"01:23:45:67:89:AB","a760_auto_init":true}'
    'profiles.json' = '{"profiles":[]}'
    'a760-firmware\rtl8761bu_fw.bin' = 'preservation fixture, not firmware'
}
$created = @()
$hashes = @{}
foreach ($relative in $fixtures.Keys) {
    $file = Join-Path $data $relative
    if (!(Test-Path -LiteralPath $file)) {
        New-Item -ItemType Directory -Force -Path (Split-Path $file) | Out-Null
        Set-Content -LiteralPath $file -Value $fixtures[$relative]
        $created += $file
    }
    $hashes[$file] = (Get-FileHash -LiteralPath $file).Hash
}
function Assert-UserData {
    foreach ($file in $hashes.Keys) {
        if ((Get-FileHash -LiteralPath $file).Hash -ne $hashes[$file]) {
            throw "Installer changed user data: $file"
        }
    }
}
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
    Assert-UserData
    Invoke-Checked (Join-Path $install 'unins000.exe') '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART'
    # Inno's uninstaller can continue in a temporary child after the launcher exits.
    $deadline = [DateTime]::UtcNow.AddSeconds(30)
    do {
        $appPresent = Test-Path -LiteralPath $exe
        $startupPresent = (Get-ItemProperty -Path $key).PSObject.Properties['SSCOnWindows']
        if (!$appPresent -and !$startupPresent) { break }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    if ($appPresent) { throw 'Uninstall left executable behind' }
    if ($startupPresent) { throw "Uninstall left startup registration behind: $($startupPresent.Value)" }
    Assert-UserData
} finally {
    if ($created.Count) { Remove-Item -LiteralPath $created -ErrorAction SilentlyContinue }
}
