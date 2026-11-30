param([string]$PortableDirectory, [string]$EvidenceDirectory)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $EvidenceDirectory | Out-Null
$started = Get-Date
$tools = Join-Path $env:RUNNER_TEMP 'eq-procdump'
$zip = "$tools.zip"
Invoke-WebRequest 'https://download.sysinternals.com/files/Procdump.zip' -OutFile $zip
Expand-Archive $zip $tools -Force
$exe = Join-Path $PortableDirectory 'SSCOnWindows.exe'
$output = Join-Path $EvidenceDirectory 'baseline-procdump.txt'
$monitor = Start-Process (Join-Path $tools 'procdump64.exe') -ArgumentList (
    '-accepteula -e -mm -n 1 -x "{0}" "{1}" --show-eq' -f $EvidenceDirectory, $exe
) -WorkingDirectory $PortableDirectory -PassThru -RedirectStandardOutput $output
if (!$monitor.WaitForExit(20000)) {
    Stop-Process -Id $monitor.Id -ErrorAction SilentlyContinue
    Get-Process SSCOnWindows -ErrorAction SilentlyContinue | Stop-Process -ErrorAction SilentlyContinue
}
Get-Content $output
Get-WinEvent -FilterHashtable @{ LogName='Application'; StartTime=$started; Id=1000,1001,1026 } -ErrorAction SilentlyContinue |
    Where-Object Message -Match 'SSCOnWindows' | Format-List TimeCreated, Id, Message |
    Out-String | Set-Content (Join-Path $EvidenceDirectory 'baseline-application-events.txt')
$dbg = "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\cdb.exe"
foreach ($dump in Get-ChildItem $EvidenceDirectory -Filter '*.dmp') {
    if (Test-Path $dbg) {
        & $dbg -z $dump.FullName -c '!analyze -v; .exr -1; .ecxr; kb; q' |
            Tee-Object -FilePath (Join-Path $EvidenceDirectory 'baseline-stack.txt')
    }
}
