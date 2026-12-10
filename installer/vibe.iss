[Setup]
AppId=VibeBrowser
AppName=Veylune
AppVersion=0.3.0
DefaultDirName={localappdata}\Programs\VibeBrowser
DefaultGroupName=Veylune
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\dist
OutputBaseFilename=Veylune-Setup-x64
SetupIconFile=..\src\vibe.ico
UninstallDisplayIcon={app}\VibeBrowser.exe
Compression=lzma2
SolidCompression=yes
ChangesAssociations=yes
DisableProgramGroupPage=yes

[Files]
Source: "..\build\x64\Release\VibeBrowser.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD_PARTY_NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{userprograms}\Vibe Browser.lnk"

[Icons]
Name: "{userprograms}\Veylune"; Filename: "{app}\VibeBrowser.exe"

[Registry]
Root: HKCU; Subkey: "Software\Classes\VibeBrowser.URL"; ValueType: string; ValueData: "Veylune URL"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\VibeBrowser.URL"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\VibeBrowser.URL\shell\open\command"; ValueType: string; ValueData: """{app}\VibeBrowser.exe"" ""%1"""
Root: HKCU; Subkey: "Software\VibeBrowser\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "Veylune"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\VibeBrowser\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "Native web browser for Windows"
Root: HKCU; Subkey: "Software\VibeBrowser\Capabilities\URLAssociations"; ValueType: string; ValueName: "https"; ValueData: "VibeBrowser.URL"
Root: HKCU; Subkey: "Software\VibeBrowser\Capabilities\URLAssociations"; ValueType: string; ValueName: "http"; ValueData: "VibeBrowser.URL"
Root: HKCU; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "Vibe Browser"; ValueData: "Software\VibeBrowser\Capabilities"; Flags: uninsdeletevalue

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
var
  Version: String;
  ClientKey: String;
  ResultCode: Integer;
begin
  if (CurStep <> ssPostInstall) or WizardSilent then Exit;
  ClientKey := 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}';
  if (RegQueryStringValue(HKLM32, ClientKey, 'pv', Version) and (Version <> '0.0.0.0') and (Version <> '')) or
     (RegQueryStringValue(HKCU, ClientKey, 'pv', Version) and (Version <> '0.0.0.0') and (Version <> '')) then Exit;
  if MsgBox('Veylune requires Microsoft Edge WebView2 Evergreen Runtime. Open the official Microsoft download page?', mbInformation, MB_YESNO) = IDYES then
    if not ShellExec('open', 'https://developer.microsoft.com/microsoft-edge/webview2/#download', '', '', SW_SHOWNORMAL, ewNoWait, ResultCode) then
      MsgBox('Could not open the WebView2 download page. Install the Evergreen Runtime from Microsoft before launching Veylune.', mbError, MB_OK);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if (CurUninstallStep = usPostUninstall) and not UninstallSilent then
    if MsgBox('Delete Veylune settings, history, sessions, and website data for this Windows account?', mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      if not DelTree(ExpandConstant('{localappdata}\Vibe Browser'), True, True, True) then
        MsgBox('Some data could not be removed. Close Veylune and remove its data folder in Local AppData.', mbInformation, MB_OK);
end;
