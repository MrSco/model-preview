; Installer for Model Preview: 3D model previews and thumbnails in File Explorer.
; Build with package.cmd (it builds the binaries first), or: ISCC.exe installer\ModelPreview.iss

#define AppName "Model Preview"
#define Build "..\build"
; Set in CMakeLists.txt (project VERSION) and read back from the built DLL.
#define AppVersion GetStringFileInfo(Build + "\ModelPreview.dll", "ProductVersion")
#define RepoUrl "https://github.com/MrSco/model-preview"

[Setup]
; The same id as the original Model Preview, whose handlers and folder this shares: installing one replaces the other.
AppId={{6F3A8E52-4C1D-4B7A-9E0B-2D5C8A71F3E4}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=MrSco
AppPublisherURL={#RepoUrl}
AppSupportURL={#RepoUrl}/issues
AppUpdatesURL={#RepoUrl}/releases
AppCopyright=© 2026 Chainreactor, MrSco. MIT licence.
VersionInfoCompany=MrSco
VersionInfoDescription={#AppName} setup
VersionInfoVersion={#AppVersion}
VersionInfoProductName={#AppName}
SetupIconFile=brand\ModelPreview.ico
UninstallDisplayIcon={app}\ModelPreview.ico
; Inno Setup picks the image closest to the display scale.
WizardImageFile=brand\wizard-large-0.bmp,brand\wizard-large-1.bmp,brand\wizard-large-2.bmp,brand\wizard-large-3.bmp
WizardSmallImageFile=brand\wizard-small-0.bmp,brand\wizard-small-1.bmp,brand\wizard-small-2.bmp,brand\wizard-small-3.bmp
DefaultDirName={autopf}\Model Preview
DisableProgramGroupPage=yes
DisableDirPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
OutputDir=..\dist
; The plain installer; tools\wrap-installer.ps1 wraps it in the branded window (ModelPreviewSetup-<version>.exe).
OutputBaseFilename=ModelPreviewSetup-{#AppVersion}-classic
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName={#AppName} (3D model previews)
; Explorer itself never loads our DLL (the handlers run in prevhost.exe and the thumbnail host,
; which PrepareToInstall stops), so there is no need to close or restart Explorer.
CloseApplications=no
RestartApplications=no

[Files]
Source: "{#Build}\ModelPreview.dll"; DestDir: "{app}"; Flags: ignoreversion regserver restartreplace uninsrestartdelete
Source: "{#Build}\ModelPreview.exe"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#Build}\StepMesher.exe"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "{#Build}\*.dll"; Excludes: "ModelPreview.dll"; DestDir: "{app}"; Flags: ignoreversion restartreplace uninsrestartdelete
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\src\vendor\cgltf\LICENSE"; DestDir: "{app}"; DestName: "LICENSE_cgltf.txt"; Flags: ignoreversion
Source: "..\src\vendor\ufbx\LICENSE"; DestDir: "{app}"; DestName: "LICENSE_ufbx.txt"; Flags: ignoreversion
Source: "..\SECURITY.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "brand\ModelPreview.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\third_party\occt\LICENSE_OCCT.txt"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist

[Tasks]
Name: "associate"; Description: "Open STL, 3MF, STEP and IGES files with Model Preview when double-clicked (change it any time in Settings > Apps > Default apps)"; Flags: unchecked
Name: "refresh"; Description: "Restart File Explorer now, so models that already have thumbnails get new ones (closes open folder windows)"

[Registry]
; File types Model Preview opens, so it is listed in Open With and in Settings > Default apps.
Root: HKLM; Subkey: "Software\Classes\ModelPreview.stl"; ValueType: string; ValueData: "STL 3D model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.3mf"; ValueType: string; ValueData: "3MF 3D model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.step"; ValueType: string; ValueData: "STEP CAD model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.iges"; ValueType: string; ValueData: "IGES CAD model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.glb"; ValueType: string; ValueData: "GLB 3D model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.gltf"; ValueType: string; ValueData: "glTF 3D model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.fbx"; ValueType: string; ValueData: "FBX 3D model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.obj"; ValueType: string; ValueData: "OBJ 3D model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.ply"; ValueType: string; ValueData: "PLY 3D model"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\ModelPreview.stl\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.stl\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.stl\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.stl\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.stl\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.3mf\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.3mf\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.3mf\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.3mf\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.3mf\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.step\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.step\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.step\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.step\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.step\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.iges\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.iges\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.iges\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.iges\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.iges\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.glb\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.glb\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.glb\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.glb\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.glb\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.gltf\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.gltf\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.gltf\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.gltf\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.gltf\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.fbx\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.fbx\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.fbx\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.fbx\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.fbx\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.obj\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.obj\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.obj\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.obj\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.obj\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.ply\DefaultIcon"; ValueType: string; ValueData: "{app}\ModelPreview.exe,0"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.ply\shell\open"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.ply\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\ModelPreview.ply\shellex\{{8895b1c6-b41f-4c1c-a562-0d564250836f}"; ValueType: string; ValueData: "{{0C0921B3-F9B2-484C-9A65-4B2A03153517}"
Root: HKLM; Subkey: "Software\Classes\ModelPreview.ply\shellex\{{e357fccd-a995-4576-b01f-234630154e96}"; ValueType: string; ValueData: "{{2172104D-0802-46A4-8351-7268BAD69792}"
Root: HKLM; Subkey: "Software\Classes\.stl\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.stl"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.3mf\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.3mf"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.step\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.step"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.stp\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.step"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.igs\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.iges"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.iges\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.iges"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.glb\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.glb"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.gltf\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.gltf"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.fbx\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.fbx"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.obj\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.obj"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\.ply\OpenWithProgids"; ValueType: string; ValueName: "ModelPreview.ply"; ValueData: ""; Flags: uninsdeletevalue
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "Model Preview"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\shell\open\command"; ValueType: string; ValueData: """{app}\ModelPreview.exe"" ""%1"""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".stl"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".3mf"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".step"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".stp"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".igs"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".iges"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".glb"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".gltf"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".fbx"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".obj"; ValueData: ""
Root: HKLM; Subkey: "Software\Classes\Applications\ModelPreview.exe\SupportedTypes"; ValueType: string; ValueName: ".ply"; ValueData: ""
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\App Paths\ModelPreview.exe"; ValueType: string; ValueData: "{app}\ModelPreview.exe"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities"; ValueType: string; ValueName: "ApplicationName"; ValueData: "Model Preview"; Flags: uninsdeletekey
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "Look at 3D models (STL, 3MF, STEP, IGES, GLB, FBX, OBJ, PLY): drag to rotate, scroll to zoom."
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".stl"; ValueData: "ModelPreview.stl"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".3mf"; ValueData: "ModelPreview.3mf"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".step"; ValueData: "ModelPreview.step"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".stp"; ValueData: "ModelPreview.step"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".igs"; ValueData: "ModelPreview.iges"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".iges"; ValueData: "ModelPreview.iges"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".glb"; ValueData: "ModelPreview.glb"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".gltf"; ValueData: "ModelPreview.gltf"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".fbx"; ValueData: "ModelPreview.fbx"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".obj"; ValueData: "ModelPreview.obj"
Root: HKLM; Subkey: "Software\ModelPreview\Capabilities\FileAssociations"; ValueType: string; ValueName: ".ply"; ValueData: "ModelPreview.ply"
Root: HKLM; Subkey: "Software\ModelPreview"; Flags: uninsdeletekeyifempty
Root: HKLM; Subkey: "Software\RegisteredApplications"; ValueType: string; ValueName: "Model Preview"; ValueData: "Software\ModelPreview\Capabilities"; Flags: uninsdeletevalue

[Icons]
Name: "{autoprograms}\Model Preview"; Filename: "{app}\ModelPreview.exe"; Comment: "Look at 3D models"

[Run]
; These run as the signed-in user, not as the administrator account that approved the prompt:
; the user's own file types and chosen apps live in their part of the registry.
Filename: "{app}\ModelPreview.exe"; Parameters: "--register-user"; Flags: runasoriginaluser runhidden waituntilterminated
Filename: "{app}\ModelPreview.exe"; Parameters: "--associate"; Tasks: associate; Flags: runasoriginaluser runhidden waituntilterminated
Filename: "{app}\ModelPreview.exe"; Parameters: "--refresh-explorer"; Tasks: refresh; Flags: runasoriginaluser runhidden waituntilterminated

[UninstallRun]
Filename: "{app}\ModelPreview.exe"; Parameters: "--unassociate"; RunOnceId: "Unassociate"; Flags: runhidden waituntilterminated
Filename: "{app}\ModelPreview.exe"; Parameters: "--unregister-user"; RunOnceId: "UnregisterUser"; Flags: runhidden waituntilterminated

[UninstallDelete]
; The STEP mesh cache of the user who uninstalls.
Type: filesandordirs; Name: "{userappdata}\..\LocalLow\ModelPreview"

[Code]
// Stop the preview and thumbnail host processes that have our DLL loaded, so its files can be
// replaced or removed without a reboot. Explorer restarts them on demand.
procedure StopHandlerHosts();
var
  Code: Integer;
begin
  Exec('powershell.exe',
    '-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command "' +
    'Get-Process prevhost,dllhost,ModelPreview -ErrorAction SilentlyContinue | ' +
    'Where-Object { try { $_.Modules.ModuleName -contains ''ModelPreview.dll'' } catch { $false } } | ' +
    'Stop-Process -Force -ErrorAction SilentlyContinue"',
    '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopHandlerHosts();
  Result := '';
end;

function InitializeUninstall(): Boolean;
begin
  StopHandlerHosts();
  Result := True;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpFinished then
    WizardForm.FinishedLabel.Caption :=
      'Model Preview is installed.' + #13#10#13#10 +
      'In File Explorer, press Alt+P to show the preview pane, then select an .stl, .3mf or .step file. ' +
      'Drag to rotate, right-drag to pan, scroll to zoom.' + #13#10#13#10 +
      'To open a model in its own window, double-click it or right-click > Open with > Model Preview.' + #13#10#13#10 +
      'If previews do not appear straight away, sign out and back in.';
end;
