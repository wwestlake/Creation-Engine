; Djehuti Engine installer (Inno Setup 6). The ONE installer definition: scripts/Build-Installer.ps1 runs it locally and the release
; workflow runs the same script in the cloud. Nothing here is meant to be compiled by hand; see docs/INSTALLER.md.
;
; Defines passed by Build-Installer.ps1 (ISCC /D...):
;   AppVersion    X.Y.Z (from the release tag, or -Version locally)
;   StageDir      assembled distribution: <StageDir>\app (the Engine) and <StageDir>\services (the shared suite service)
;   OutputDir     where the Setup executable is written
;   BrandingDir   generated wizard images and icon
;   LicenseFile   the Engine licence shown on the licence page
;   SourceCommit  commit the binaries were built from (informational)
;   Configuration Debug or Release (informational; recorded in the version text)

#ifndef AppVersion
  #error AppVersion must be supplied (Build-Installer.ps1 does this).
#endif

#define AppName       "Djehuti Engine"
#define AppPublisher  "LagDaemon Software"
#define AppUrl        "https://lagdaemon.com"
#define AppAuthor     "William W. Westlake, Jr."
#define AppContact    "wwestlake@lagdaemon.com"
#define AppExe        "DjehutiEngineEditor.exe"
; Stable application identity: every release uses this id, so a new version upgrades the installed one. NEVER change it.
#define AppIdGuid     "4C8F9EE6-D3C8-4B52-ADE6-D37500070055"
#define ServiceExe    "DjehutiSuiteVfsService.exe"
#define SuiteKey      "SOFTWARE\LagDaemon Software\Djehuti Suite"

[Setup]
AppId={{{#AppIdGuid}}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppUrl}
AppSupportURL=mailto:{#AppContact}
AppContact={#AppContact}
AppUpdatesURL={#AppUrl}
AppCopyright=Copyright © 2026 {#AppAuthor}
VersionInfoCopyright=Copyright © 2026 {#AppAuthor}
VersionInfoVersion={#AppVersion}.0
VersionInfoCompany={#AppPublisher}
VersionInfoDescription={#AppName} Setup
VersionInfoProductName={#AppName}
VersionInfoProductVersion={#AppVersion}
DefaultDirName={code:GetDefaultAppDir}
UsePreviousAppDir=yes
DisableProgramGroupPage=yes
DisableDirPage=no
LicenseFile={#LicenseFile}
OutputDir={#OutputDir}
OutputBaseFilename=DjehutiEngine-{#AppVersion}-Windows-x64-Setup
SetupIconFile={#BrandingDir}\djehuti-engine.ico
WizardImageFile={#BrandingDir}\wizard-large.bmp
WizardSmallImageFile={#BrandingDir}\wizard-small.bmp
WizardStyle=modern
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
Compression=lzma2/max
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
MinVersion=10.0
CloseApplications=yes
RestartApplications=no
SetupMutex=DjehutiEngineSetupMutex

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Messages]
WelcomeLabel1=Welcome to {#AppName} {#AppVersion}
WelcomeLabel2=This installs [name/ver] from {#AppPublisher}: the Editor, the game runtime templates for the Player and the Server, the FRust runtime and the engine's resources.%n%nIt also installs the Djehuti Suite storage service if the suite does not already have it. Your projects and settings live in your Djehuti Suite storage and are never touched by this installer.%n%nClose other programs before you continue.
FinishedHeadingLabel=Djehuti Engine {#AppVersion} is installed
FinishedLabel={#AppName} has been installed. Your projects and settings were left exactly as they were.

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut"; GroupDescription: "Shortcuts:"; Flags: unchecked

[Files]
; The Engine itself. Everything under the stage's app folder, replaced on upgrade.
Source: "{#StageDir}\app\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion
; The suite's shared storage service. It belongs to the whole suite (Station and others use it), so: it goes in the suite's Services
; folder, an installed copy that is the same or newer is kept, and it is NEVER removed by this uninstaller.
Source: "{#StageDir}\services\{#ServiceExe}"; DestDir: "{code:GetServicesDir}"; Flags: uninsneveruninstall restartreplace

[Registry]
; Where the suite and its services live; the same values Djehuti Station's installer writes. Written only if absent: another
; suite app's installation is authoritative. Never removed on uninstall (shared).
Root: HKLM; Subkey: "{#SuiteKey}"; ValueType: string; ValueName: "SuiteDir"; ValueData: "{code:GetSuiteDir}"; Flags: createvalueifdoesntexist
Root: HKLM; Subkey: "{#SuiteKey}"; ValueType: string; ValueName: "ServicesDir"; ValueData: "{code:GetServicesDir}"; Flags: createvalueifdoesntexist

[Icons]
Name: "{autoprograms}\{#AppName}\{#AppName}"; Filename: "{app}\{#AppExe}"; WorkingDir: "{app}"
Name: "{autoprograms}\{#AppName}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; WorkingDir: "{app}"; Tasks: desktopicon

[InstallDelete]
; The runtime templates are build output replaced wholesale by each release (stale files from an older release must not linger).
Type: filesandordirs; Name: "{app}\runtime-templates"

[UninstallDelete]
; Only files the program itself generated beside the executable. User projects, preferences, assets and world data live in the
; suite's storage (VFS), never in the install folder, and are not touched.
Type: filesandordirs; Name: "{app}\logs"

[Run]
Filename: "{app}\{#AppExe}"; Description: "Start {#AppName}"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent

[Code]
function ReadSuiteValue(const Name: String): String;
begin
  if not RegQueryStringValue(HKLM64, '{#SuiteKey}', Name, Result) then
    Result := '';
  Result := Trim(Result);
  if (Result <> '') and (Result[Length(Result)] = '\') then
    Delete(Result, Length(Result), 1);
end;

{ An installed suite is the starting point, so the Engine joins it; otherwise Program Files\Djehuti Suite. }
function GetDefaultAppDir(Param: String): String;
var
  Suite: String;
begin
  Suite := ReadSuiteValue('SuiteDir');
  if Suite = '' then
    Suite := ExpandConstant('{autopf}\Djehuti Suite');
  Result := Suite + '\{#AppName}';
end;

{ The suite folder is the parent of the Engine's folder unless a suite is already registered. }
function GetSuiteDir(Param: String): String;
begin
  Result := ReadSuiteValue('SuiteDir');
  if Result = '' then
    Result := ExtractFileDir(RemoveBackslash(WizardDirValue));
end;

{ An installed service folder is reused (one copy for the whole suite); otherwise <suite>\Services. }
function GetServicesDir(Param: String): String;
begin
  Result := ReadSuiteValue('ServicesDir');
  if Result = '' then
    Result := GetSuiteDir('') + '\Services';
end;

function VersionPart(var S: String): Integer;
var
  P: Integer;
  Item: String;
begin
  P := Pos('.', S);
  if P = 0 then begin Item := S; S := ''; end
  else begin Item := Copy(S, 1, P - 1); Delete(S, 1, P); end;
  Result := StrToIntDef(Item, 0);
end;

function CompareVersions(A, B: String): Integer;
var
  I, PA, PB: Integer;
begin
  Result := 0;
  for I := 1 to 4 do
  begin
    PA := VersionPart(A);
    PB := VersionPart(B);
    if PA <> PB then
    begin
      if PA > PB then Result := 1 else Result := -1;
      Exit;
    end;
  end;
end;

{ Installing an older version over a newer one is refused. }
function InitializeSetup(): Boolean;
var
  Installed: String;
begin
  Result := True;
  if RegQueryStringValue(HKLM64, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{{#AppIdGuid}}_is1', 'DisplayVersion', Installed) then
    if CompareVersions(Installed, '{#AppVersion}') > 0 then
    begin
      SuppressibleMsgBox('A newer version of {#AppName} (' + Installed + ') is already installed. This installer is version {#AppVersion}.', mbError, MB_OK, IDOK);
      Result := False;
    end;
end;
