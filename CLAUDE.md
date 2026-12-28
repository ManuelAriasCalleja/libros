# CLAUDE.md

Guía para Claude Code (claude.ai/code) al trabajar en este repositorio.

## Qué es esto

Catálogo de escritorio de colecciones de libros electrónicos, en C++20 y Qt 6. Tiene que
compilar en **Windows** (MSVC y MinGW) y en Linux. El usuario de referencia no sabe
informática, y **los ficheros de libros no se tocan jamás**, con una sola excepción: los que él mismo
manda quitar, repetidos (E-6) o con algún problema (E-8).

Al retomar, leer primero [`docs/estado.md`](docs/estado.md). Las especificaciones
([`docs/especificaciones.md`](docs/especificaciones.md)) son de Manuel: los requisitos se
citan por su código (E-5, M-3, NF-1) en comentarios y pruebas.

## Idioma

Código en inglés. En español: comentarios, documentación, commits, textos del programa **y
las tablas y columnas de la base de datos** (las especificaciones les dan nombre en español).

## Compilar y probar

```bash
cmake --preset debug && cmake --build build && ctest --preset debug
cmake --preset asan  && cmake --build build-asan && ctest --preset asan   # antes de subir nada
```

## Cómo está repartido

- `modules/core` (`libros_core`): `Store` (todo el SQL; las correcciones en `StoreEdit.cpp`, la
  agrupación en `StoreDuplicates.cpp` y buscar en `StoreSearch.cpp`), `Resolve` (de las fuentes a lo que se enseña), `Migrations` (el esquema), `Scanner`,
  `DirectoryWalker`, `FormatReader` (interfaz y registro), `Search`, `Devices` y `DeviceCopy` (copiar al eReader), `Converter` y `Convert` (a EPUB, con Calibre), `Cleanup` y `Trash` (quitar repetidos y los que tienen algún problema), y lo que normaliza:
  `Text`, `AuthorNames`, `FileNames`, `Values`, `Hash`. `Inside` dice si algo está dentro de una colección, también por enlaces,
  y `FileContents` compara ficheros enteros y espera a que lleguen al disco. `CatalogFile` mira el catálogo sin abrirlo y lleva
  los candados. Qt Core y Qt Sql; nunca Qt Widgets.
- `modules/formats` (`libros_formats`): un lector por formato (todo el XML, con `SafeXml`) y las fuentes de metadatos externos
  (Calibre). El núcleo no los conoce: `FormatReader` y `MetadataSource` son las interfaces.
- `modules/covers` (`libros_covers`): portadas en miniatura. Qt Gui, sin ventanas.
- `app` (`libros_gui` + ejecutable `libros`): la ventana. Solo habla con `Library` (núcleo) y con
  `CoverLoader`; ni SQL ni ficheros de libros.
  Con qué programa se abre cada formato lo decide `Viewers`; los encuentran `DesktopEntries` (Linux) y
  `WindowsHandlers` (Windows).
- `cli`: `libros-cli`, con sus pruebas (`tst_cli` ejecuta el programa).

## Reglas de trabajo

1. **Solo `Store` ejecuta SQL**, salvo `CalibreSource`, que lee la base de datos de Calibre en
   modo `immutable`: cualquier otro crearía ficheros auxiliares dentro de la colección.
2. **Nada abre un fichero de libro si no es en solo lectura**, ni crea nada en una colección, salvo `Convert` en la de los
   convertidos (`Collection::converted`).
   `tst_scanner::scanNeverTouchesTheCollection` lo vigila. Solo `Cleanup` quita ficheros, y ninguno que el usuario
   no haya visto en la lista y confirmado: ante cualquier duda, se queda. En las pruebas, nunca la papelera de verdad:
   `Library::trash`, como `listVolumes`. Ni el Calibre de verdad: `findConverter`.
3. **No estar no es lo mismo que no poder mirar.** Raíz inaccesible o vacía, carpeta sin
   permiso o lectura a medias: los libros quedan «no disponibles», nunca «desaparecidos».
4. **La identidad es la huella, no la ruta.** Los movimientos se emparejan antes de leer nada
   y se aplican en una transacción, soltando primero todas las rutas.
5. **Un reescaneo nunca pisa una corrección** (tabla `correccion`).
6. **Una migración publicada no se toca.** Lo están las siete que hay (la 0.4.0 lleva hasta la 7): todo cambio
   del esquema va en una migración nueva, probada con una copia de un catálogo de verdad.
7. **SQLite no tiene estadísticas y elige a ciegas.** Un filtro nuevo es una consulta sencilla que da sus obras
   (`worksWhere`, en `StoreSearch.cpp`), no otra condición en una grande. Al unir tablas, `CROSS JOIN` desde la que
   tiene que ir primero. Se añade a `everyFilterGivesWhatItSays` y a `noFilterIsSlow`.
8. Al cambiar lo que extrae un lector, subir su `version()`.
9. **Nada de las colecciones reales entra en el repositorio**: ni catálogos, ni títulos, autores
   o carpetas, ni cuántos libros hay; tampoco en pruebas, comentarios, documentación o mensajes
   de commit. Los ejemplos son inventados (Julio Ferrán, Eva Nadal) y los libros de las pruebas
   los hace `EpubBuilder`. Antes de subir, cruzar lo que se sube con un catálogo de verdad. Para probar con libros de verdad, `--catalogo` en una carpeta temporal.
10. Compatibilidad: Qt 6.4 y GCC 13 (Ubuntu 24.04).

11. Los textos de la ventana, con `tr` y en español. Después de cambiarlos, `lupdate` (el de Qt 6:
    `/usr/lib/qt6/bin/lupdate`, o el objetivo `libros_lupdate`) y traducir los de todos los idiomas de
    `Languages.cpp`; en `libros_es.ts` van solo los plurales. `tst_app` falla si queda alguno sin traducir.
12. Nunca lanzar el programa sin `--catalogo`, `--cache` y `--ajustes` en una carpeta temporal: sin
    ellos usa el catálogo de verdad de quien lo ejecuta.

13. En las pruebas, las señales que llegan de otro hilo se esperan con `SignalRecorder`, no con
    `QSignalSpy`: este no cuenta las que llegan antes de `wait`, y la prueba falla a veces. Y se
    espera al estado definitivo, no al primero que se parezca.
    Los límites de tiempo, con `allowed(ms)` (`TimeLimit.hpp`), o comparando dos tamaños si lo que se mira es
    que no sea cuadrático: la compilación remota va hasta veinte veces más despacio.

14. **Toda operación del usuario sobre los datos se apunta en el historial**, con cómo deshacerla y con lo que
    se pidió, para rehacerla (`Store::redo`), y se añade a `tst_edit::everythingCanBeUndone`. Si no cambia
    nada, no se apunta nada.
15. Los números de los textos traducibles, con `%Ln`, para que lleven separador de miles.

16. **Los ficheros no son de fiar.** Nada recursivo con lo que traigan, y todo con topes: de memoria, de
    profundidad, de cuántos. El XML, con `SafeXml`; lo que se guarda lo limpia `Resolve`. Un error de lectura
    (`WatchedFile`) no es un libro estropeado.
17. En la ventana se actúa sobre lo elegido (`chosenWork`, `selectedWorks`), no sobre el elemento en el que
    está el teclado (`currentWork`): no siempre es el mismo.
18. Lo que viene de los libros no es ni HTML ni un atajo: `PlainText.hpp`.

19. **Qué hay en una carpeta y si algo existe, con `Folder.hpp`**, no con `std::filesystem`: en el instalador de
    Windows (MinGW) pasa por la biblioteca de C del sistema, que en muchos no admite las rutas `\\?\`.
20. **Que se parezcan no es que sean iguales.** La huella rápida solo mira el principio y el final: antes de dar algo por
    copiado, o de quitarlo, se compara entero (`haveSameContents`). Y antes de escribir, la ruta de verdad y no la escrita:
    puede ser un enlace hacia una colección (`collectionAt`).

## Convenciones

Estilo de Qt, miembros con guion bajo al final, `.clang-format` (WebKit, 120 columnas). Los
commits empiezan por el área: `[core]`, `[formats]`, `[cli]`, `[docs]`, `[ci]`.
