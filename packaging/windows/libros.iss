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
; Lo que pide Qt 6.8.
MinVersion=10.0.17763
OutputDir={#Output}
OutputBaseFilename=Libros-{#Version}-instalar
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Languages]
; El primero es el que se propone si el sistema no está en ninguno de ellos.
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"
Name: "fr"; MessagesFile: "compiler:Languages\French.isl"
Name: "it"; MessagesFile: "compiler:Languages\Italian.isl"
Name: "pt"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[CustomMessages]
es.DesktopIcon=Crear un icono en el escritorio
en.DesktopIcon=Create a desktop icon
de.DesktopIcon=Desktopsymbol erstellen
fr.DesktopIcon=Créer une icône sur le bureau
it.DesktopIcon=Crea un’icona sul desktop
pt.DesktopIcon=Criar um ícone na área de trabalho
es.Run=Abrir Libros
en.Run=Open Libros
de.Run=Libros öffnen
fr.Run=Ouvrir Libros
it.Run=Apri Libros
pt.Run=Abrir o Libros

[Tasks]
Name: "desktop"; Description: "{cm:DesktopIcon}"; Flags: unchecked

[InstallDelete]
; Lo de la versión anterior, que podría no encajar con lo nuevo. Solo si de verdad hay una: la carpeta la
; elige quien instala, y podría ser una con otras cosas.
Type: filesandordirs; Name: "{app}\platforms"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\sqldrivers"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\imageformats"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\iconengines"; Check: IsUpgrade
Type: filesandordirs; Name: "{app}\styles"; Check: IsUpgrade
Type: files; Name: "{app}\Qt6*.dll"; Check: IsUpgrade
Type: files; Name: "{app}\lib*.dll"; Check: IsUpgrade

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Libros"; Filename: "{app}\libros.exe"
Name: "{autodesktop}\Libros"; Filename: "{app}\libros.exe"; Tasks: desktop

[Run]
Filename: "{app}\libros.exe"; Description: "{cm:Run}"; Flags: nowait postinstall skipifsilent

[Code]
var
  Upgrade: Boolean;

function IsUpgrade: Boolean;
begin
  Result := Upgrade;
end;

{ Se mira antes de copiar nada: después, siempre estaría. }
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Upgrade := FileExists(ExpandConstant('{app}\libros.exe')) and FileExists(ExpandConstant('{app}\unins000.exe'));
  Result := '';
end;
