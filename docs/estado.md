# Estado

## Hecho: fase 1

Núcleo y línea de órdenes: esquema, lector de epub 2 y 3, reconocimiento por firma de los
demás formatos (metadatos por el nombre), escáner incremental con huellas, movimientos,
duplicados exactos e incidencias, y búsqueda por metadatos en todas las colecciones a la vez;
cada resultado dice dónde está.

Además de lo que pedían las especificaciones:

- **Calibre**: se leen los `metadata.db` y los `.opf` que haya junto a los libros. Campo a
  campo manda la corrección del usuario, luego Calibre, luego el fichero, luego el nombre. En
  `metadato_extraido` queda lo que dijo cada uno. Las columnas personalizadas no se leen.
- **Más formatos**: doc, docx, odt, rtf, txt, html, mht, lit, chm, djvu, ps, lrf, pdb, cbr y
  cb7, por el nombre del fichero.
- **Comprimidos** (zip, rar, 7z, ace): cada uno es un libro. De los zip y los rar se guardan
  además los nombres de los documentos que llevan dentro, y se pueden buscar. De uno partido
  en volúmenes solo cuenta el primero que haya.

Los objetivos NF-1, NF-4, NF-5, NF-6 y NF-8 se han comprobado con una colección de tamaño
parecido al de diseño. Los datos de esa colección no están en el repositorio a propósito.

## Hecho: fase 2, aplicación mínima

Primer arranque con un solo botón, escaneo en segundo plano con progreso, lista (portadas o
tabla), búsqueda mientras se escribe, filtros (colección, carpeta, formato, idioma, etiqueta,
año; autor y serie desde la ficha), ficha con «Abrir» y «Mostrar en carpeta», lista de libros con
problemas, preferencias, español e inglés.

- **`Library`** (en el núcleo) es lo único con lo que habla la ventana: todo se pide y se
  responde con señales, desde seis hilos con su propia conexión.
- **El modelo de la lista** recibe todos los resultados como números y pide los datos de cada
  libro, y su portada, cuando se van a pintar.
- **Las portadas** se guardan en la caché por huella de contenido, y la caché se recorta al
  arrancar si pasa de 500 MB. Solo se decodifican JPEG, PNG, GIF, WebP y BMP, reconocidos por el
  programa y no por los complementos de Qt.
- NF-3 y NF-7 medidos con una colección de tamaño parecido al de diseño: lista a la vista en
  menos de una décima de segundo, y la interfaz nunca bloqueada más de 25 ms.

## Hecho: fase 3, metadatos

- **Corregir** los datos de uno o de varios libros; dar por buenos los deducidos; volver a los del
  fichero. Ningún reescaneo pisa lo corregido.
- **Repetidos**: se proponen los que tienen un fichero idéntico, el mismo título y autor, o el mismo
  ISBN. **Nada se agrupa solo**: las especificaciones dicen «se proponen», y el usuario los agrupa
  en bloque o de uno en uno. Los que solo coinciden en el ISBN salen sin marcar, porque hay ISBN mal
  puestos. «No son el mismo» se recuerda.
- **Autores**: unir varios en uno (los nombres quedan como alias), cambiar el nombre, y sugerencias
  de los que se parecen.
- **Revisar**: datos incompletos, sin portada, sin autor, sin idioma, idénticos, repetidos,
  corregidos y agrupados. «Sin portada» no cuenta los cómics ni lo que está en Calibre.
- **Búsquedas guardadas** (B-8).
- **Deshacer** todo lo anterior, hasta cien operaciones, y **rehacer** lo deshecho hasta que se haga otra
  cosa; también al volver a abrir el programa. Quitar una colección olvida las dos cosas.

Cómo está hecho:

- El **historial** guarda lo justo para volver atrás: de una corrección, el valor anterior de cada
  campo que se tocó; de una agrupación, de qué obra era cada edición. Al agrupar, las obras de las
  que se toman las ediciones **no se borran**: se quedan vacías y sin verse, con sus correcciones.
- Lo mismo con los autores que se unen. Si se borraran, SQLite podría dar su número a otro y
  deshacer sería imposible.
- `tst_edit::everythingCanBeUndone` hace operaciones al azar y las deshace todas, comparando el
  catálogo entero en cada paso. Al tocar algo de aquí, pasarla con `LIBROS_SEMILLAS=600`.
- Migrar un catálogo antiguo va con un candado entre procesos, y la copia de seguridad solo aparece
  cuando está completa.

## Hecho: copiar al eReader

Pedido por Manuel el 19 de diciembre de 2026. Las especificaciones dejan fuera de la primera versión
la *sincronización* con dispositivos, y eso sigue así: esto solo copia, en una dirección, los libros
elegidos.

- `Devices` reconoce Kindle, Kobo, PocketBook, Tolino y Nook por sus carpetas. Un disco extraíble de
  otra marca también se ofrece, avisando de que no se ha reconocido; un disco externo fijo, no.
- De cada libro se copia **un** fichero, el del formato que mejor abra ese eReader. No se convierte
  nada: si no abre ninguno, se dice (un Kindle no enseña los epub copiados por cable).
- El fichero se llama «Título - Autor», con los datos corregidos. Lo corregido **no** va dentro del
  fichero (M-8), así que el eReader puede enseñar los datos originales.
- En el eReader solo se añade: no se borra ni se sustituye nada, y lo que ya está no se repite. Si no
  caben todos no se copia ninguno, y nunca queda un libro a medias.
- No se escribe en un eReader que sea, a la vez, una colección (E-11).
- Copiar no cambia el catálogo, así que no se apunta en el historial.

Probado con carpetas que imitan las de cada marca, **no con un eReader de verdad**. Los que se conectan
por MTP, como los Kindle más recientes, no se ven como un disco y no se pueden usar.

## Hecho: con qué programa se abre cada libro

Pedido por Manuel el 20 de diciembre de 2026. Va más allá de I-4, que dice «la aplicación asociada en el
sistema»: si nadie la ha elegido, esa es la primera de una lista, y con Calibre instalado los epub se abrían
con su **editor**.

- `Viewers` decide, y no depende del sistema: los que sirven para leer, primero; entre ellos, el que el
  usuario haya puesto en su escritorio; después, por la lista de los buenos de cada formato. Los editores y
  los gestores de bibliotecas solo salen si no hay otra cosa.
- En Preferencias, «Programas para abrir los libros»: solo los formatos que hay en el catálogo y que abre
  más de un programa. Si el elegido se desinstala, se vuelve al más adecuado.
- `DesktopEntries` lee los lanzadores de Linux, y `WindowsHandlers` pregunta a Windows por los de «Abrir
  con». Si no se encuentra ninguno, se deja al sistema, como antes.
- **LibreOffice se abre con `--view`**, se llame como se llame su programa (`libreoffice25.2`, `libreoffice.writer`): si no, deja un `.~lock.*#` en la carpeta de los libros (E-11). Word
  hace algo parecido, y no tiene una opción para evitarlo.
- El visor de Calibre abre formatos que su lanzador no declara (azw3, lit, lrf, chm…): se le ofrecen.

`WindowsHandlers` **no se ha probado en Windows**: solo se ha comprobado que no tiene errores con las
cabeceras de MinGW. Las listas de los buenos son una opinión: están en la tabla de `Viewers.cpp`.

## Hecho: que un catálogo grande no la bloquee

El 20 de diciembre de 2026, con un catálogo del tamaño del de diseño, al elegir una colección o una carpeta la
lista dejaba de responder durante minutos. Los filtros y el orden iban en una sola consulta, y SQLite, que sin
estadísticas decide a ciegas, recorría todos los ficheros de la colección por cada libro.

- **Cada filtro es ahora una consulta sencilla** que da sus libros sin ordenar, y los conjuntos se cruzan en
  memoria (`StoreSearch.cpp`). El orden es una lista ya hecha que se recorre una vez. Ningún filtro cuesta más
  que una pasada por una tabla.
- **Lo calculado se guarda hasta que cambia el catálogo** (`SearchCache`), lo cambie esta conexión u otra:
  cambiar el orden o seguir escribiendo con un filtro puesto ya no repite el trabajo.
- **Buscar tiene su propio hilo**: aunque una búsqueda tarde, la ficha y las filas siguen llegando.
- De los recuentos, los repetidos y los autores, si se piden varias veces seguidas, solo se hace la última.
- La ficha recorría el catálogo entero para encontrar los repetidos de un libro. Ya no.
- Con todos los libros elegidos, la ventana los miraba uno a uno varias veces (`SelectedRows.hpp`).

Medido en Release, la primera vez y las siguientes: colección o carpeta, de no acabar en 4 s a 130 ms y 20 ms;
los demás filtros, de 390 ms a 125 ms y 20 ms; la ficha, de 20 ms a 1 ms; los recuentos, de 750 ms a 330 ms. Lo
más lento que queda es el filtro de libros repetidos la primera vez tras un cambio: 0,7 s, en su hilo. La
ventana no se bloquea más de 80 ms, y eso al arrancar.

`tst_store::everyFilterGivesWhatItSays` compara cada filtro con la consulta más directa posible, y
`noFilterIsSlow` vigila los tiempos. La versión de depuración tarda varias veces más: para usar el programa a
diario, la Release.

## En curso: en Windows no encontraba ningún libro

El 20 de diciembre de 2026, con el instalador 0.1.0, al elegir una carpeta no salía ningún fichero, ni de ella ni
de las subcarpetas, y sin ningún aviso. Las pruebas remotas, en Windows Server 2025, pasaban.

- **Lo que creemos que era, sin confirmar en ese ordenador**: para saber qué es cada fichero se usaba
  `std::filesystem`, que con MinGW llama a la biblioteca de C de Windows (MSVCRT). En algunos Windows dice que no
  existe nada cuya ruta empiece por `\\?\`, y el programa lo tomaba por ficheros recién borrados.
- `Folder.cpp` pregunta ahora directamente a Windows, para recorrer las carpetas y para abrir un libro.
- El instalador se prueba también en Windows Server 2022, con subcarpetas y con una unidad entera en FAT32, como
  un USB.

## Hecho: idiomas

Desde el 26 de diciembre de 2026, además de en español y en inglés, la ventana está en alemán, francés,
italiano y portugués (el de Brasil). `Languages` dice cuáles hay y cuál toca. El instalador de Windows está en
los seis; el de Linux y `libros-cli`, no: el primero, en español e inglés (`idioma.sh`), y el segundo, en español.

Las cuatro traducciones nuevas **no las ha leído nadie que hable esas lenguas**. `tst_app` comprueba que no
falte ningún texto, que no se pierda ningún `%1` y que los atajos no se repitan.

La captura del README (`docs/captura.png`) es de libros inventados.

## Hecho: quitar ficheros repetidos

Pedido por Manuel el 28 de diciembre de 2026, que cambió para ello E-6 e I-6. Con lo del apartado siguiente, es
**la única excepción** a que los ficheros de libros no se tocan. Está en *Editar > Quitar ficheros repetidos* y en la
lista de los repetidos.

- `planCleanup` (en `Cleanup`) decide qué sobra de cada libro, sin tocar nada: los formatos que se marquen, si está
  también en otro; los del mismo formato, menos el mejor (portada y tamaño); los idénticos, menos uno. Si dos
  empatan en todo pero no son idénticos, se quedan los dos. Las traducciones y los otros números de una serie no
  cuentan como el mismo libro. Lo que está en Calibre solo se quita si se marca aparte: Calibre no se entera.
- Entran los libros que ya tienen varios ficheros y los repetidos sin duda; los que solo comparten ISBN, si el
  usuario los marca en la lista de repetidos.
- `cleanUp` comprueba cada fichero justo antes: que él y el que se queda siguen como se catalogaron, que el que se
  queda se puede leer, que no son el mismo fichero visto por dos sitios y, si se quita por idéntico, que lo es byte a
  byte. Ante la duda, no se quita y se dice por qué.
- Va a la papelera del sistema (`Trash`). Donde no la hay se borra del todo, y solo si se avisó en la confirmación.
  En Windows solo se cuenta con ella en los discos fijos: en los demás el sistema puede borrar sin decirlo.
- El libro del fichero quitado se junta con el del que se queda, para no perder lo corregido. Deshacer devuelve lo
  que siga en la papelera; rehacer lo vuelve a comprobar todo.
- **Vale lo que el usuario vio**: `Discard` lleva cómo eran los dos ficheros al enseñar la lista (`FileStamp`), y si alguno
  ha cambiado desde entonces, se queda. Si la carpeta no está accesible no se quita nada ni se deshace nada.
- Al deshacer solo vuelve lo que es suyo: el fichero de la papelera se reconoce por su tamaño y su huella.
- Un enlace no es una copia, y el fichero al que lleva no se propone.
- Las pruebas usan una papelera de mentira. La de verdad solo se prueba en Linux, con `XDG_DATA_HOME` en una carpeta
  de prueba. **En Windows no se ha probado con una papelera de verdad**, ni con unidades de red.

## Hecho: quitar los que tienen algún problema

Pedido por Manuel el mismo día, según el tipo de problema (E-8). Está en la lista de libros con algún problema, a la que
se llega desde el aviso de abajo.

- Una casilla por problema, con cuántos hay, marca todos los suyos; también se marcan de uno en uno. De entrada no hay
  ninguno marcado. La confirmación dice cuántos de cada problema.
- Se ofrecen los vacíos, los estropeados, los protegidos y los que no corresponden a su tipo (`isBookFault`). Los que
  fallan por el disco, un permiso, una carpeta o un nombre **no**: el libro puede estar bien. De los protegidos y los de
  otro tipo se avisa de que quizá se abran con otro programa. Los de Calibre, aparte, como en los repetidos.
- Aquí no se queda otro en su lugar, así que antes de quitar cada uno se comprueba que sigue como se catalogó y **se
  vuelve a leer** (`currentIssue`, lo mismo que hace el escáner): si ya no le pasa lo mismo, se queda. Un volumen de un
  comprimido partido se queda si están los demás.
- Va por el mismo camino que los repetidos (`cleanUp`, papelera, historial). Es otra operación del historial,
  `quitar_con_problemas`, y al deshacerla el fichero vuelve con su estado y su problema, sin escanear.
- Lo común de los dos diálogos está en `RemovalDialog`.

La letra de la línea de estado es algo mayor que la del resto (`ScanBar::setBaseFont`), también a petición suya. Si
los avisos no caben al lado, bajan de línea.

## Hecho: convertir a EPUB

Pedido por Manuel el 28 de diciembre de 2026, que cambió para ello el alcance de las especificaciones. Está en
*Libros > Convertir a EPUB* (F8) y en el menú de cada libro.

- Lo hace **Calibre**, como programa aparte (`ebook-convert`). `Converter` lo busca en el PATH, en `/opt/calibre`, en lo
  que apunta su instalador en el registro de Windows y en Flatpak, y lo ejecuta. Si no está, `ConvertDialog` explica cómo
  instalarlo en ese sistema (`CalibreHelp`: Windows, Debian y Ubuntu, Fedora, openSUSE, Arch y los demás) y vuelve a
  mirar sin salir de ahí. El programa no instala nada.
- **Calibre no toca las colecciones**: se le da una copia, y el resultado va a una carpeta «Libros convertidos», en los
  documentos del usuario o dentro de la que elija. Es siempre una carpeta propia: si se guardaran en la elegida, entraría
  en el catálogo todo lo demás que hubiera en ella.
- **Los convertidos salen en el catálogo**: esa carpeta se añade como colección al acabar la primera conversión, y se
  escanea después de cada una. Es la **única excepción a E-11**, decidida por Manuel el mismo día. La marca
  `coleccion.de_convertidos` (migración 5), y no el nombre: en cualquier otra se rechaza, también al elegir la carpeta
  (`conversionPlace`, `convertToEpub`). Exportar y copiar al eReader siguen sin guardar nada en ninguna.
- El convertido y el original entran como dos libros. **No se agrupan solos**: al acabar, el diálogo ofrece ponerlos juntos
  (`Library::joinCopies`), y si no se hace siguen entre los repetidos (M-6). Es una operación del historial, como agrupar.
  - Se hace en el hilo del escaneo, detrás del que mete los convertidos en el catálogo: se puede pedir enseguida.
  - Mandan los datos del original (`groupWorks` con `keepFirst`), salvo que el usuario haya corregido la copia.
  - `Store::joinableCopies` deja fuera lo dudoso: una copia que ya es parte de otro libro (se juntarían dos originales),
    lo que se ha dicho que es distinto, y las que ya estaban en la carpeta si pueden ser de más de un libro.
- De cada libro se convierte **un** fichero, el del formato que mejor sale (`convertibleFormats`). Los que ya están en
  EPUB se dejan. En la carpeta solo se añade: lo que ya está convertido no se repite.
- Llevan el título y los autores del catálogo, también los corregidos: el fichero es nuevo, así que no va contra M-8.
- Los protegidos no se intentan: ni se le dan a Calibre.
- Calibre va con una configuración vacía, sin los complementos del usuario. Al parar se le corta a él y a los que haya
  lanzado, y no queda nada a medias. Lo que hace se comprueba leyéndolo: si no es un epub que se pueda leer, no vale.
- No se apunta en el historial: es un fichero nuevo que entra al escanear, como cualquier otro, y no una operación sobre
  los datos.
- **Cada libro tiene su EPUB** (tabla `convertido`): si dos se llaman igual, el segundo lleva un número, y no se da por
  convertido con el del otro. El nombre de una copia que el usuario ha borrado no se reutiliza mientras el catálogo la recuerde.
- Se comprueba antes de cada uno que hay sitio. Si el programa se muere, Calibre se muere con él, y la carpeta de trabajo que
  quede la quita la siguiente conversión.

Las pruebas usan un Calibre de mentira (`fake_convert`). Al probar a mano, `carpeta_convertidos` tiene que estar en una carpeta
temporal **que exista**, y además `HOME` en otra: si aquella no vale, el programa propone los documentos de verdad. Con el de
verdad se ha probado en Linux, con el 8.5 y el 9.21 de su página y libros inventados en mobi, azw3, fb2, docx, odt, rtf, lit, lrf,
pdb, pdf, txt, cbz y cb7. **No se ha probado** en Windows, ni con el de Flatpak, ni con chm, cbr y djvu.

## Hecho: segunda revisión de errores

El 28 de diciembre de 2026, antes de la 0.4.0. Qué se encontró, qué se comprobó y qué queda, en
[`docs/revision.md`](revision.md), «Segunda revisión».

## Descartada: fase 4, texto completo

El usuario no quiere localizar libros por su contenido (2026-11-30). No hay código: la columna
`coleccion.texto_completo` se queda sin uso, y `indice_texto` no se crea.

## Fase 5, otros formatos y distribución

Hecho:

- **Lectores** de mobi y azw3 (`MobiReader`: cabecera EXTH), fb2 (`Fb2Reader`), cómics
  (`ComicInfo.xml`) y PDF (`PdfInfo`: el diccionario Info, con tablas o flujos de referencias).
- **Lo que dice un PDF es un indicio** (`BookMetadata::weak`, la fila `indicio` de
  `metadato_extraido`): casi siempre es basura («Microsoft Word - x.doc», «Administrador»). Solo
  confirma: si concuerda con el nombre del fichero, decide qué parte es el autor, recupera las
  tildes y el libro deja de estar incompleto. Nunca sustituye al nombre.
- **Mejor deducción por el nombre**: letras estropeadas (CP850, UTF-8 leído como Latin-1), un autor
  conocido pesa más que una coma, nombres que son solo un número, guion pegado. Al cambiar algo
  aquí, medirlo: los títulos internos de los epub y mobi dicen qué era lo correcto.
- El idioma de la cabecera de los mobi no se usa: hay programas que ponen siempre inglés.
- **Copias de seguridad** (`Backups`): una al día como mucho, al acabar de escanear y si el catálogo
  ha cambiado. En `copias/`, junto al catálogo, en gzip; se comprueban al hacerlas y al
  recuperarlas. Quedan las tres últimas y la última de cada una de las últimas cuatro semanas.
  Recuperar exige el catálogo cerrado (`Session` cierra la ventana y la vuelve a abrir) y aparta el
  de ahora en `.antes-de-recuperar`.
- **Exportación** (`Export`) de la lista que se ve, a CSV o JSON. No escribe en las colecciones, ni
  por medio de enlaces, y protege las hojas de cálculo de los títulos que empiezan como una fórmula.

- **Instalador de Windows** (`packaging/windows`, Inno Setup, con MinGW) y **paquete de Linux**
  (`packaging/linux`, un `.tar.gz` hecho en Debian 12). Los hace y los prueba la compilación remota
  en sistemas sin Qt, y los deja como artefactos. El de Linux no lleva `libEGL`, `libGL`,
  `fontconfig` ni lo demás que es de cualquier escritorio; `libOpenGL` sí, que no todos la traen.
- **Icono** (`app/icons/libros.svg`; los PNG y el `.ico` los saca `packaging/iconos.sh` y van en el
  repositorio) y **lanzador** de Linux. En el paquete, `poner-en-el-menu.sh` lo pone en el menú del
  usuario con la ruta de la carpeta; con `--escritorio`, también en el escritorio.
- **Memoria** (NF-6). En Linux, la biblioteca de C se queda con lo que el programa libera, y tras
  escanear una colección grande eso era la mayor parte de lo que ocupaba: `Library` lo devuelve al
  sistema dos segundos después del último trabajo (`releaseFreeMemory`), y `tst_library` vigila que lo
  haga. La caché de SQLite es de 8 MB por conexión; con 64 no se ganaba tiempo. Con una colección de
  tamaño parecido al de diseño, un rato de uso pasa de más de 700 MB a menos de 300. En Windows no se
  ha medido.
- **Instalador de Linux** (`cabecera.run` más el `.tar.gz`; dentro, `instalar.sh`): para el usuario,
  en `~/.local/opt/libros`, **nunca en `~/.local/share/libros`, que es la del catálogo**. Se prepara al
  lado y se cambia de golpe. No sustituye ni borra una carpeta que no lleve su marca, ni un icono que
  no sea suyo. `probar-instalador.sh` lo vigila, y corre como un usuario sin privilegios.
- **Instalar lo compilado aquí** (`instalar-compilado.sh`): compila en Release y se lo pasa a `instalar.sh`, sin
  bibliotecas, porque usa el Qt del sistema. Los lanzadores hechos a mano que abran lo de `build*` van a la papelera:
  si no, el programa saldría dos veces. Con espacios en la ruta del código, Qt 6.8 no deja compilar.
- **Licencia**: GPL versión 3, solo esa. Los paquetes llevan su texto y el de la LGPL, por Qt.
- **«Acerca de»** como el de md-editor. La foto crece con la letra.
- **Dos zooms**: la letra de todo el programa y el tamaño de las portadas de la lista (50-200 %), que
  se mide con la letra del sistema y por eso no cambia con la otra. Al cambiar de tamaño, lo que se
  miraba sigue a la vista. Con 100 000 libros ningún paso pasa de 30 ms (NF-7). Las miniaturas son
  de 480 × 720, lo que miden las portadas más grandes en una pantalla densa. Hasta la 0.3 eran de 240 × 360: esas se
  vuelven a sacar del libro cuando se ven (`-720` en el nombre distingue las nuevas), y si el disco no está se usan
  mientras tanto. En memoria se guardan reducidas a unos pocos tamaños (`BookModel::setCoverHeight`).

- **Revisión exhaustiva** ([`docs/revision.md`](revision.md)): qué se miró, qué se encontró y qué queda por
  decidir. Lo que cambia para quien programe:
  - `CatalogFile` mira la cabecera del catálogo antes de abrirlo y lleva los candados: uno mientras se migra o
    se recupera una copia, y otro, entre procesos, mientras se escanea.
  - La **migración 3** añade `distinto_grupo` («no son el mismo» de un grupo grande, que por parejas serían
    cientos de miles) y pone al día `autor_orden`.
  - El escáner distingue lo que no se ha podido mirar de lo que no está en cada paso, y empareja los movidos
    también cuando se ven tarde. Cambiar algo ahí sin pasar el modelo aleatorio es jugársela.
  - `SafeXml` para todo el XML, y topes en cada lector. Con la versión nueva de los lectores de epub, mobi, fb2,
    zip y rar, el primer escaneo relee esos ficheros.
  - Las correcciones pendientes se guardan al cerrar, y se reintentan si el catálogo está ocupado.

Falta:

- El paquete de Linux es un `.tar.gz` y no un AppImage.
- En el paquete de Linux, la ventana solo se ha probado sin pantalla; y el icono del escritorio, sin
  ningún escritorio.
- Que Manuel lo pruebe. Al abrirlo se releen los ficheros de los formatos cuyo lector ha cambiado;
  las correcciones no se tocan.

Límites conocidos: los fb2 hechos con conversores traen a veces un título que no lo es, y se usa.
Un PDF cifrado se cataloga por el nombre. Si dos partes del nombre son posibles autores y nada lo
aclara, se sigue suponiendo «Título - Autor».

## Decisiones tomadas (sección 12 de las especificaciones)

1. **El núcleo depende de Qt Core y Qt Sql.** Resuelve Unicode, rutas largas de Windows y
   SQLite sin más bibliotecas. Con zlib, son las únicas dependencias.
2. **Un catálogo único** para todas las colecciones (lo exige E-11). Buscar es siempre buscar
   en todas.
3. **Las colecciones no se solapan.** Se rechaza también una que contenga el catálogo.
4. **Un fichero desaparecido se conserva indefinidamente**, oculto en las búsquedas.
5. **XXH64 propio** como huella (60 líneas, comprobado con los valores de referencia).
6. No se miran los ficheros ocultos ni las papeleras. No se siguen los enlaces a carpetas.
7. Tampoco las piezas de las páginas web guardadas, ni los txt, html y comprimidos de la
   carpeta de un programa instalado (la que tiene bibliotecas .dll).
8. Los .exe no se catalogan, aunque sean libros autoejecutables: «Abrir» ejecutaría un programa
   desconocido.
9. «Datos incompletos» es que falta el título o el autor en los metadatos.

## Por decidir

Estado de lectura, valoración y notas; escribir metadatos en el epub.

## Límites conocidos

- Un fichero que cambia sin que cambien su tamaño ni su fecha no se nota (es como lo define
  E-3).
- Con el nombre del fichero como única fuente puede salir el título y el autor cambiados,
  sobre todo en nombres «Autor - Título» sin nada que lo aclare.
