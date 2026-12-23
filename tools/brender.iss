; Inno Setup script. Use tools/package.ps1, which builds the application first.
#ifndef AppDir
  #error Start this through tools/package.ps1
#endif
#define AppVersion GetVersionNumbersString(AppDir + "\Brender.exe")

[Setup]
AppId={{5E0C1A53-7B0F-4C0E-9C1B-3B7A4B6B8D21}
AppName=Brender
AppVersion={#AppVersion}
AppVerName=Brender
DefaultDirName={autopf}\Brender
DisableProgramGroupPage=yes
; Installs for the current user without administrator rights, or for everyone if that is picked at the start.
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; The first Windows version that lets a program use UTF-8 file names.
MinVersion=10.0.18362
SetupIconFile=..\assets\brender.ico
UninstallDisplayIcon={app}\Brender.exe
UninstallDisplayName=Brender
; Windows keeps showing the icon of the version before otherwise.
ChangesAssociations=yes
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
OutputDir=..\dist
OutputBaseFilename=Brender-Setup
VersionInfoVersion={#AppVersion}

[Tasks]
Name: desktopicon; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
; Collected by package.ps1.
Source: "{#AppDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs

[InstallDelete]
; Files of an older version must not mix with the new ones.
Type: files; Name: "{app}\shaders\*.slang"
Type: filesandordirs; Name: "{app}\evaluation"

[UninstallDelete]
; Python stores compiled modules in there.
Type: filesandordirs; Name: "{app}\evaluation"
Type: dirifempty; Name: "{app}"

[Icons]
Name: "{autoprograms}\Brender"; Filename: "{app}\Brender.exe"
Name: "{autodesktop}\Brender"; Filename: "{app}\Brender.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Brender.exe"; Description: "{cm:LaunchProgram,Brender}"; Flags: nowait postinstall skipifsilent
; After an update that was started in the program, see src/ui/Updater.cpp.
Filename: "{app}\Brender.exe"; Parameters: "{code:Reopen}"; Flags: nowait runasoriginaluser; Check: IsUpdate

[Code]
function IsUpdate: Boolean;
begin
  Result := WizardSilent and (ExpandConstant('{param:update|0}') = '1');
end;

function Reopen(Param: String): String;
begin
  Result := ExpandConstant('{param:reopen|}');
  if Result <> '' then
    Result := '"' + Result + '"';
end;
