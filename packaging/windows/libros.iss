; Instalador de Windows (NF-15), para Inno Setup 6. Se instala para el usuario, sin permisos de
; administrador, y no toca nada de los libros: el catálogo está en %LOCALAPPDATA%\libros y no se
; borra al desinstalar.
;
;   iscc /DVersion=x.y.z /DSource=<carpeta con el programa> /DOutput=<carpeta> libros.iss

[Setup]
AppId={{7E0C5D52-5B0C-4B2C-9B5B-6C1F7C1B0A35}
AppName=Libros
AppVersion={#Version}
AppPublisher=Manuel Arias Calleja
AppCopyright=Copyright (C) 2026 Manuel Arias Calleja
SetupIconFile=..\..\app\icons\libros.ico
VersionInfoVersion={#Version}
DefaultDirName={autopf}\Libros
DefaultGroupName=Libros
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
UninstallDisplayIcon={app}\libros.exe
OutputDir={#Output}
OutputBaseFilename=Libros-{#Version}-instalar
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Languages]
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
es.DesktopIcon=Crear un icono en el escritorio
en.DesktopIcon=Create a desktop icon
es.Run=Abrir Libros
en.Run=Open Libros

[Tasks]
Name: "desktop"; Description: "{cm:DesktopIcon}"; Flags: unchecked

[InstallDelete]
; Lo de la versión anterior, que podría no encajar con lo nuevo.
Type: filesandordirs; Name: "{app}\platforms"
Type: filesandordirs; Name: "{app}\sqldrivers"
Type: files; Name: "{app}\*.dll"

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Libros"; Filename: "{app}\libros.exe"
Name: "{autodesktop}\Libros"; Filename: "{app}\libros.exe"; Tasks: desktop

[Run]
Filename: "{app}\libros.exe"; Description: "{cm:Run}"; Flags: nowait postinstall skipifsilent
