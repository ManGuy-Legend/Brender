; Inno Setup script. Use tools/package.ps1, which builds the application first.
#define AppVersion GetVersionNumbersString("..\build\Brender.exe")
#ifndef CrtDir
  #error Start this through tools/package.ps1
#endif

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
WizardStyle=modern
Compression=lzma2/max
SolidCompression=yes
OutputDir=..\dist
OutputBaseFilename=Brender-Setup
VersionInfoVersion={#AppVersion}

[Tasks]
Name: desktopicon; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\build\Brender.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\build\brender-cli.exe"; DestDir: "{app}"; Flags: ignoreversion
; The part of Open Image Denoise for Intel graphics cards needs a runtime that is not here, the processor is used instead.
Source: "..\build\*.dll"; Excludes: "OpenImageDenoise_device_sycl.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#CrtDir}\msvcp140.dll"; DestDir: "{app}"; Flags: ignoreversion
; Blender's own scene evaluation, a program of its own with its libraries and data.
Source: "..\build\evaluation\*"; DestDir: "{app}\evaluation"; Flags: ignoreversion recursesubdirs
Source: "{#CrtDir}\msvcp140_*.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#CrtDir}\*.dll"; DestDir: "{app}\evaluation"; Flags: ignoreversion
Source: "{#CrtDir}\vcruntime140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#CrtDir}\vcruntime140_1.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\shaders\*.slang"; DestDir: "{app}\shaders"; Flags: ignoreversion
Source: "..\build\colormanagement\*"; DestDir: "{app}\colormanagement"; Flags: ignoreversion recursesubdirs
Source: "..\docs\details.md"; DestDir: "{app}"; DestName: "README.md"; Flags: ignoreversion
Source: "..\extern\bui\LICENSE"; DestDir: "{app}\licenses"; DestName: "BUI (GPL-3.0).txt"; Flags: ignoreversion
Source: "..\extern\bui\THIRD_PARTY_NOTICES.md"; DestDir: "{app}\licenses"; DestName: "BUI third party notices.md"; Flags: ignoreversion
; The evaluation is Blender code, so the program as a whole falls under the GPL, version 3.
Source: "{#BlenderDir}\release\license\license.md"; DestDir: "{app}\licenses"; DestName: "Blender libraries.md"; Flags: ignoreversion
Source: "{#BlenderDir}\release\license\spdx\*"; DestDir: "{app}\licenses\spdx"; Flags: ignoreversion

[InstallDelete]
; Files of an older version must not mix with the new ones.
Type: files; Name: "{app}\shaders\*.slang"
Type: filesandordirs; Name: "{app}\evaluation"

[Icons]
Name: "{autoprograms}\Brender"; Filename: "{app}\Brender.exe"
Name: "{autodesktop}\Brender"; Filename: "{app}\Brender.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Brender.exe"; Description: "{cm:LaunchProgram,Brender}"; Flags: nowait postinstall skipifsilent
