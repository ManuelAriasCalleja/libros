# Libros

Cataloga colecciones de libros electrónicos y permite encontrarlos al instante, **sin
modificar nunca los ficheros**. C++20, Qt 6 y SQLite; Linux y Windows.

Hechas las fases 1 (núcleo y línea de órdenes), 2 (ventana) y 3 (corregir, agrupar y deshacer); en
curso, la 5 (otros formatos, copias de seguridad, exportación e instaladores). Las especificaciones están en [`docs/especificaciones.md`](docs/especificaciones.md) y lo hecho y lo
pendiente en [`docs/estado.md`](docs/estado.md).

## Descargar

- **[Descargar para Windows](https://github.com/ManuelAriasCalleja/libros/releases/latest/download/Libros-instalar-windows.exe)** (Windows 10 u 11, de 64 bits)
- **[Descargar para Linux](https://github.com/ManuelAriasCalleja/libros/releases/latest/download/Libros-instalar-linux.run)** (Debian 12, Ubuntu 24.04,
  Fedora o posteriores), o el [paquete sin instalador](https://github.com/ManuelAriasCalleja/libros/releases/latest/download/Libros-linux-x86_64.tar.gz)

En Windows basta con abrir el fichero descargado y seguir los pasos. Si sale «Windows protegió su PC», es
porque el instalador no está firmado: **Más información** y luego **Ejecutar de todas formas**. En Linux,
ver [más abajo](#instalar-en-linux).

## Compilar

Hace falta CMake 3.21, Ninja, Qt 6.4 o posterior y, en Linux, zlib
(`sudo apt install cmake ninja-build qt6-base-dev qt6-tools-dev qt6-l10n-tools libqt6sql6-sqlite
zlib1g-dev`). En Windows
zlib se descarga sola al configurar.

```bash
cmake --preset release && cmake --build build-release && ctest --preset release
```

## Instalar en Linux

El instalador pone el programa en `~/.local/opt/libros`, sin permisos de administrador, y su
icono en el escritorio y en el menú. El catálogo está en otra carpeta y no se toca.

```bash
sh Libros-instalar-linux.run            # instala, o actualiza
sh Libros-instalar-linux.run --quitar   # desinstala; vale también ~/.local/opt/libros/desinstalar.sh
```

El paquete se descomprime donde se quiera: el programa es `libros`. Con `poner-en-el-menu.sh` sale en
el menú, con `--escritorio` también en el escritorio, y con `--quitar` deja de salir.

## Hacer los instaladores

Los hace y los prueba la compilación remota (`gh workflow run compilar.yml`), que los deja como
artefactos. Los enlaces de arriba llevan a la última versión publicada en GitHub: al publicar otra, los
ficheros tienen que llamarse igual. Los de Linux se pueden hacer también aquí, con Docker:

```bash
mkdir -p salida && docker run --rm -v "$PWD":/src:ro -v "$PWD/salida":/out debian:12 \
    bash /src/packaging/linux/en-contenedor.sh 0.2.0
```

## Usar

```bash
build-release/app/libros
```

La primera vez pide la carpeta de los libros; después los pone al día al arrancar. Con el
teclado: `Ctrl+F` buscar, flecha abajo o Intro para pasar a la lista, Intro para abrir, `F5`
actualizar, `F2` corregir, `F7` copiar al eReader, `Ctrl+G` agrupar, `Ctrl+Z` deshacer, `Ctrl+1` portadas, `Ctrl+2` lista.

El tamaño de la letra y el de las portadas van cada uno por su lado: `Ctrl++`, `Ctrl+-` y `Ctrl+0`
(normal) para la letra, y `Alt++`, `Alt+-` o el deslizador de arriba para las portadas. `Ctrl` y la
rueda del ratón cambian las portadas sobre ellas, y la letra en lo demás.

«Abrir» usa el programa más adecuado de los instalados para ese tipo de libro, y nunca un editor si hay
un lector. Si hay varios, en Preferencias se elige cuál. Para novelas (epub, mobi, azw3, fb2) va bien
[Foliate](https://johnfactotum.github.io/foliate/), solo en Linux, o el visor de Calibre; para PDF y
cómics, Okular en Linux y SumatraPDF en Windows.

### Línea de órdenes

Usa el mismo catálogo que la ventana.

```bash
libros-cli coleccion añadir <carpeta> "Mis libros"   # añade y escanea
libros-cli escanear                                 # pone al día todas
libros-cli buscar garcia marq
libros-cli --orden autor --limite 50 buscar faro
libros-cli ficha 42
libros-cli incidencias
libros-cli duplicados
libros-cli exportar lista.csv faro                   # o .json; sin texto, todos
libros-cli copias                                   # y «copias hacer», «copias recuperar <fichero>»
```

Devuelve 0 si ha ido bien, 1 si no, 2 si alguna colección no está disponible y 3 si se ha interrumpido.

El catálogo se guarda en `~/.local/share/libros/catalogo.sqlite` (en Windows,
`%LOCALAPPDATA%\libros`); con `--catalogo` se usa otro. Las copias de seguridad, que se hacen solas,
están a su lado, en `copias`: son ficheros gzip.

## Licencia

Software libre, con la licencia [GNU GPL versión 3](LICENSE) (solo esa versión). Copyright © 2026
Manuel Arias Calleja. El código fuente está en <https://github.com/ManuelAriasCalleja/libros>. Las bibliotecas que llevan los paquetes, en
[`packaging/LICENCIAS.txt`](packaging/LICENCIAS.txt).
