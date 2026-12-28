; PrismRT Viewer's setup program for Windows, for Inno Setup 6.7 or later. tools/package_viewer.py compiles it:
;
;     ISCC.exe /DPackage=<finished folder> /DLabel=<version in the file's name> /DNumbers=<1.2.3> setup.iss
;
; It installs for the current user alone, without an administrator, and is not signed.

#if Ver < EncodeVer(6, 7, 0)
  #error Inno Setup 6.7 or later is needed, for the pictures in PNG files and the dark mode
#endif

#define Name "PrismRT Viewer"
#define Program "PrismRT Viewer.exe"
#define Site "https://joaovbs96.github.io/prism-rt/viewer/"
#define FileClass "PrismRTViewer.Scene"
; Windows and later versions of this program know the viewer by this number: it never changes.
#define Id "{B4B8FA6B-7875-4482-AB34-4C6A4C7B3C1A}"

[Setup]
AppId={{#Id}
AppName={#Name}
AppVersion={#Label}
AppVerName={#Name} {#Label}
AppPublisher=PrismRT
AppPublisherURL={#Site}
AppSupportURL={#Site}
AppUpdatesURL={#Site}
VersionInfoVersion={#Numbers}
VersionInfoDescription={#Name} Setup
UninstallDisplayName={#Name}
UninstallDisplayIcon={app}\{#Program}
PrivilegesRequired=lowest
; {localappdata}\Programs, which keeps the paths of the package's files short enough.
DefaultDirName={autopf}\{#Name}
DisableProgramGroupPage=yes
DisableWelcomePage=no
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0
; The script looks for a running viewer itself.
CloseApplications=no
ChangesAssociations=yes
Compression=lzma2
SolidCompression=yes
LZMAUseSeparateProcess=yes
WizardStyle=modern dynamic
SetupIconFile=artwork\prismrt-viewer.ico
; For 100% to 250% scaling: Setup takes the nearest size and stretches it. The pictures suit the light and the dark mode.
WizardImageFile=artwork\wizard-*.png
WizardImageFileDynamicDark=artwork\wizard-*.png
WizardSmallImageFile=artwork\small-*.png
WizardSmallImageFileDynamicDark=artwork\small-*.png

[Messages]
WinVersionTooLowError={#Name} needs Windows 11, or Windows 10. This Windows is older.
WindowsVersionNotSupported={#Name} needs Windows on an Intel or AMD processor with 64 bits (x64). This PC has another processor or a 32-bit Windows.
WelcomeLabel2=This installs [name/ver] for your user account. It needs no administrator.%n%nPrismRT Viewer is a small window that shows a USD scene or a MaterialX material, rendered by PrismRT. It is a preview.
ConfirmUninstall=Do you want to remove %1?%n%nPrepared materials and shaders stay in AppData\Local\PrismRT, and the logs of runs with an error in AppData\Local\Temp\prismrt-viewer, both in your user folder. You can delete them at any time.

[CustomMessages]
Desktop=Create a &desktop shortcut
OpenWith=Offer it under "&Open with" for USD and MaterialX files (they keep their program)
Running={#Name} is running. Close its window, then click Retry. It can take some minutes until it has ended. If no viewer is open, restart Windows.
LongPath=This folder's path is too long: Windows could not open every file in it. Choose a folder whose path has fewer than 160 characters.
OldVersion=The installed version could not be removed. Restart Windows, then run this setup program again.

[Tasks]
Name: openwith; Description: "{cm:OpenWith}"
Name: desktop; Description: "{cm:Desktop}"; Flags: unchecked

[Files]
Source: "{#Package}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\{#Name}"; Filename: "{app}\{#Program}"
Name: "{autodesktop}\{#Name}"; Filename: "{app}\{#Program}"; Tasks: desktop

[Registry]
Root: HKA; Subkey: "Software\Classes\{#FileClass}"; ValueType: string; ValueData: "3D scene or material"; Flags: uninsdeletekey; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\{#FileClass}\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#Name}"; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\{#FileClass}\DefaultIcon"; ValueType: string; ValueData: "{app}\{#Program},0"; Tasks: openwith
; The name under Open with.
Root: HKA; Subkey: "Software\Classes\{#FileClass}\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "{#Name}"; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\{#FileClass}\shell\open\command"; ValueType: string; ValueData: """{app}\{#Program}"" ""%1"""; Tasks: openwith
; Only a value in the list of programs that can open the type. The type's own program is another value, which stays.
#dim Types[5] {".usda", ".usdc", ".usd", ".usdz", ".mtlx"}
#define Number 0
#sub OfferType
Root: HKA; Subkey: "Software\Classes\{#Types[Number]}"; Flags: uninsdeletekeyifempty; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\{#Types[Number]}\OpenWithProgids"; Flags: uninsdeletekeyifempty; Tasks: openwith
Root: HKA; Subkey: "Software\Classes\{#Types[Number]}\OpenWithProgids"; ValueType: string; ValueName: "{#FileClass}"; ValueData: ""; Flags: uninsdeletevalue; Tasks: openwith
#endsub
#for {Number = 0; Number < 5; Number++} OfferType

[Run]
Filename: "{app}\{#Program}"; Description: "{cm:LaunchProgram,{#Name}}"; Flags: nowait postinstall skipifsilent

[Code]
const
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#Id}_is1';

{ Windows opens no file of a running program for writing. }
function InUse(const FileName: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  if FileExists(FileName) then
    try
      { For reading and writing, shared with others. }
      Stream := TFileStream.Create(FileName, $42);
      Stream.Free;
    except
      Result := True;
    end;
end;

function ViewerRuns(const Folder: String): Boolean;
begin
  Result := InUse(Folder + '\{#Program}') or InUse(Folder + '\bin\hydra_viewport_host.exe') or
    InUse(Folder + '\bin\PrismRT.exe') or InUse(Folder + '\python\prism_python.exe');
end;

{ Asks until the viewer has ended. False when the user gives up; without a user at once. }
function ViewerEnded(const Folder: String): Boolean;
begin
  Result := True;
  while Result and ViewerRuns(Folder) do
    Result := SuppressibleMsgBox(CustomMessage('Running'), mbError, MB_RETRYCANCEL, IDCANCEL) = IDRETRY;
end;

function PathFits(const Folder: String): Boolean;
begin
  Result := Length(Folder) < 160;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := (CurPageID <> wpSelectDir) or PathFits(WizardDirValue);
  if not Result then
    SuppressibleMsgBox(CustomMessage('LongPath'), mbError, MB_OK, IDOK);
end;

{ The installed version's own uninstaller removes it, so that no file of it stays between those of the new one. }
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Folder, Uninstaller: String;
  Code, Tries: Integer;
begin
  Result := '';
  if not PathFits(ExpandConstant('{app}')) then
    Result := CustomMessage('LongPath')
  else if not ViewerEnded(ExpandConstant('{app}')) then
    Result := CustomMessage('Running')
  else if RegQueryStringValue(HKA, UninstallKey, 'UninstallString', Uninstaller) then
  begin
    Uninstaller := RemoveQuotes(Uninstaller);
    Folder := RemoveBackslashUnlessRoot(ExtractFilePath(Uninstaller));
    if FileExists(Uninstaller) then
    begin
      if not ViewerEnded(Folder) then
        Result := CustomMessage('Running')
      else
      begin
        Exec(Uninstaller, '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART', '', SW_HIDE, ewWaitUntilTerminated, Code);
        { It deletes itself last, a moment after it has ended. }
        Tries := 0;
        while FileExists(Uninstaller) and (Tries < 100) do
        begin
          Sleep(100);
          Tries := Tries + 1;
        end;
        if FileExists(Uninstaller) then
          Result := CustomMessage('OldVersion')
        else
          { After that it still removes the empty folder. }
          Sleep(500);
      end;
    end;
  end;
end;

function InitializeUninstall: Boolean;
begin
  Result := ViewerEnded(ExpandConstant('{app}'));
end;
