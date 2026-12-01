# Instala en silencio, comprueba que funciona sin nada de Qt en el sistema y desinstala.
param([Parameter(Mandatory)][string]$Installer)
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:RUNNER_TEMP 'prueba libros ñ'
$app = Join-Path $root 'programa'
$books = Join-Path $root 'mis libros'
$catalog = Join-Path $root 'datos\catalogo.sqlite'
New-Item -ItemType Directory -Force $books | Out-Null
Set-Content -Path (Join-Path $books 'Nadal, Eva - El faro.txt') -Value 'hola'

$p = Start-Process -Wait -PassThru $Installer -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', "/DIR=`"$app`"", "/LOG=`"$root\instalar.log`""
if ($p.ExitCode -ne 0) { Get-Content "$root\instalar.log" -Tail 40; throw "El instalador ha fallado: $($p.ExitCode)" }
Get-ChildItem -Recurse $app | ForEach-Object { $_.FullName.Substring($app.Length) } | Out-Host

# Solo el sistema: si falta alguna biblioteca, aquí no arranca.
$path = $env:PATH
$env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
Remove-Item Env:QT_PLUGIN_PATH, Env:QML2_IMPORT_PATH, Env:QT_ROOT_DIR -ErrorAction SilentlyContinue
$cli = Join-Path $app 'libros-cli.exe'
& $cli --catalogo $catalog coleccion añadir $books 'Prueba' | Out-Host
if ($LASTEXITCODE -ne 0) { throw "libros-cli no funciona: $LASTEXITCODE" }
$found = (& $cli --catalogo $catalog buscar faro) -join "`n"
$found | Out-Host
if ($found -notmatch 'El faro') { throw 'La búsqueda no encuentra el libro' }
& $cli --catalogo $catalog copias hacer | Out-Host
if ($LASTEXITCODE -ne 0) { throw 'La copia de seguridad no funciona' }

foreach ($license in 'GPL-3.txt', 'LGPL-3.txt', 'LICENCIAS.txt') {
    if (-not (Test-Path (Join-Path $app $license))) { throw "Falta $license" }
}
# El icono y los datos del programa.
$info = (Get-Item (Join-Path $app 'libros.exe')).VersionInfo
if ($info.ProductName -ne 'Libros' -or $info.LegalCopyright -notmatch 'GPL-3.0') { throw "Los datos de libros.exe no están: $($info | Out-String)" }

# La ventana: que siga abierta al cabo de un rato, y que no la haya cerrado un error.
$gui = Start-Process -PassThru (Join-Path $app 'libros.exe') -ArgumentList '--catalogo', "`"$catalog`"", '--cache', "`"$root\cache`"", '--ajustes', "`"$root\ajustes.ini`""
Start-Sleep -Seconds 10
$gui.Refresh()
if ($gui.HasExited) { throw "La ventana se ha cerrado sola: $($gui.ExitCode)" }
$title = $gui.MainWindowTitle
"Título de la ventana: «$title»" | Out-Host
if ($title -notmatch 'Libros') { throw 'No se ve la ventana del programa' }
$gui.CloseMainWindow() | Out-Null
if (-not $gui.WaitForExit(20000)) { $gui.Kill(); throw 'La ventana no se cierra' }
if ($gui.ExitCode -ne 0) { throw "La ventana ha terminado con $($gui.ExitCode)" }
$env:PATH = $path

# Desinstalar quita el programa y deja el catálogo y los libros.
$u = Start-Process -Wait -PassThru (Join-Path $app 'unins000.exe') -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
Start-Sleep -Seconds 5 # el desinstalador acaba de borrarse a sí mismo después
if (Test-Path (Join-Path $app 'libros.exe')) { throw 'El programa sigue ahí' }
if (-not (Test-Path $catalog)) { throw 'Se ha borrado el catálogo' }
if (-not (Test-Path (Join-Path $books 'Nadal, Eva - El faro.txt'))) { throw 'Se ha borrado un libro' }
'El instalador funciona.' | Out-Host
