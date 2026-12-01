# Libros

Cataloga colecciones de libros electrónicos y permite encontrarlos al instante, **sin
modificar nunca los ficheros**. C++20, Qt 6 y SQLite; Linux y Windows.

Hechas las fases 1 (núcleo y línea de órdenes), 2 (ventana) y 3 (corregir, agrupar y deshacer); en
curso, la 5 (otros formatos, copias de seguridad, exportación e instaladores). Las especificaciones están en [`docs/especificaciones.md`](docs/especificaciones.md) y lo hecho y lo
pendiente en [`docs/estado.md`](docs/estado.md).

## Compilar

Hace falta CMake 3.21, Ninja, Qt 6.4 o posterior y, en Linux, zlib
(`sudo apt install cmake ninja-build qt6-base-dev qt6-tools-dev qt6-l10n-tools libqt6sql6-sqlite
zlib1g-dev`). En Windows
zlib se descarga sola al configurar.

```bash
cmake --preset release && cmake --build build-release && ctest --preset release
```

## Instalar sin compilar

La compilación remota (`gh workflow run compilar.yml`) deja como artefactos un instalador de Windows
y un paquete de Linux (Debian 12, Ubuntu 24.04, Fedora o posteriores), que se descomprime donde se
quiera: el programa es `libros`. Con `poner-en-el-menu.sh` sale en el menú del escritorio, y con
`poner-en-el-menu.sh --quitar` deja de salir.

## Usar

```bash
build-release/app/libros
```

La primera vez pide la carpeta de los libros; después los pone al día al arrancar. Con el
teclado: `Ctrl+F` buscar, flecha abajo o Intro para pasar a la lista, Intro para abrir, `F5`
actualizar, `F2` corregir, `Ctrl+G` agrupar, `Ctrl+Z` deshacer, `Ctrl+1` portadas, `Ctrl+2` lista.

El tamaño de la letra y el de las portadas van cada uno por su lado: `Ctrl++`, `Ctrl+-` y `Ctrl+0`
(normal) para la letra, y `Alt++`, `Alt+-` o el deslizador de arriba para las portadas. `Ctrl` y la
rueda del ratón cambian las portadas sobre ellas, y la letra en lo demás.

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

El catálogo se guarda en `~/.local/share/libros/catalogo.sqlite` (en Windows,
`%LOCALAPPDATA%\libros`); con `--catalogo` se usa otro. Las copias de seguridad, que se hacen solas,
están a su lado, en `copias`: son ficheros gzip.

## Licencia

Software libre, con la licencia [GNU GPL versión 3](LICENSE) (solo esa versión). Copyright © 2026
Manuel Arias Calleja. Las bibliotecas que llevan los paquetes, en
[`packaging/LICENCIAS.txt`](packaging/LICENCIAS.txt).
