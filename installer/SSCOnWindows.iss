#ifndef StageDir
  #error StageDir must point to the ZIP staging directory
#endif

[Setup]
AppId=SSCOnWindows.x64
AppName=SSCOnWindows
AppVersion=0.2.0
DefaultDirName={localappdata}\Programs\SSCOnWindows
DefaultGroupName=SSCOnWindows
OutputBaseFilename=SSCOnWindows-Setup-x64
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.22000
PrivilegesRequired=lowest
WizardStyle=modern
Compression=lzma2
SolidCompression=yes
DisableProgramGroupPage=no
AppMutex=Local\SSCOnWindows.WinUI

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "korean"; MessagesFile: "compiler:Languages\Korean.isl"

[CustomMessages]
english.StartMenu=Create a Start menu shortcut
korean.StartMenu=시작 메뉴 바로가기 만들기
english.Desktop=Create a desktop shortcut
korean.Desktop=바탕화면 바로가기 만들기
english.AutoStart=Start SSCOnWindows at Windows sign-in
korean.AutoStart=Windows 로그인 시 SSCOnWindows 시작
english.StartTray=Launch in the system tray at sign-in
korean.StartTray=로그인 시 시스템 트레이에서 시작
english.FirstRun=Launch SSCOnWindows
korean.FirstRun=SSCOnWindows 실행

[Tasks]
Name: "startmenu"; Description: "{cm:StartMenu}"
Name: "desktopicon"; Description: "{cm:Desktop}"; Flags: unchecked
Name: "autostart"; Description: "{cm:AutoStart}"; Flags: unchecked
Name: "autostart\tray"; Description: "{cm:StartTray}"; Flags: unchecked

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\SSCOnWindows"; Filename: "{app}\winui\SSCOnWindows.exe"; Tasks: startmenu
Name: "{userdesktop}\SSCOnWindows"; Filename: "{app}\winui\SSCOnWindows.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\winui\SSCOnWindows.exe"; Description: "{cm:FirstRun}"; Flags: nowait postinstall skipifsilent

[Code]
const
  RunKey = 'Software\Microsoft\Windows\CurrentVersion\Run';
  RunName = 'SSCOnWindows';
  ResumeKey = 'Software\Microsoft\Windows\CurrentVersion\RunOnce';

function InstalledRunCommand: String;
begin
  Result := '"' + ExpandConstant('{app}\winui\SSCOnWindows.exe') + '"';
end;

procedure RemoveOwnRunEntry;
var
  Value, Command: String;
begin
  Command := InstalledRunCommand;
  if RegQueryStringValue(HKCU, RunKey, RunName, Value) and
     ((CompareText(Value, Command) = 0) or
      (CompareText(Value, Command + ' --start-in-tray') = 0)) then
    RegDeleteValue(HKCU, RunKey, RunName);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Command: String;
begin
  if CurStep <> ssPostInstall then exit;
  if WizardIsTaskSelected('autostart') then begin
    Command := InstalledRunCommand;
    if WizardIsTaskSelected('autostart\tray') then Command := Command + ' --start-in-tray';
    if not RegWriteStringValue(HKCU, RunKey, RunName, Command) then
      RaiseException('SSCOnWindows could not register Windows sign-in startup.');
  end else
    RemoveOwnRunEntry;
end;

procedure RemoveOwnResumeEntry;
var
  Value: String;
begin
  if RegQueryStringValue(HKCU, ResumeKey, 'SSCOnWindows.SetupResume', Value) and
     (CompareText(Value, InstalledRunCommand + ' --resume-setup') = 0) then
    RegDeleteValue(HKCU, ResumeKey, 'SSCOnWindows.SetupResume');
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then begin
    RemoveOwnRunEntry;
    RemoveOwnResumeEntry;
  end;
end;
