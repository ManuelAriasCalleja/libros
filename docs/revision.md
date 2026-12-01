# Revisión exhaustiva de errores

Empezada el 2026-12-01, sobre `ddf2bc8`. Este documento es el plan y, a medida que se sigue, el resultado.

## Reglas de la revisión

- Un fallo solo cuenta si se reproduce. Primero una prueba que falla, después el arreglo, y después se
  rompe el arreglo para ver que la prueba lo nota.
- Un commit por fallo o por grupo de fallos con la misma causa. En local: nada se sube ni se lanza.
- Nada de las colecciones de verdad en el repositorio. El catálogo de verdad, solo en copia y en una
  carpeta temporal. El programa, siempre con `--catalogo`, `--cache` y `--ajustes`.
- Lo que sea una decisión de Manuel (cambia lo que hace el programa, no lo corrige) no se toca: se apunta.
- Gravedad: **1** pierde o estropea datos, o toca los libros; **2** resultado equivocado, cierre inesperado
  o bloqueo; **3** lentitud, memoria, o algo que no se entiende; **4** detalle.

## Plan

| | Qué | Cómo |
| --- | --- | --- |
| 1 | Punto de partida | Las pruebas en debug, release y asan. Cobertura con gcov: qué no prueba nadie |
| 2 | Análisis estático | Avisos de gcc y clang al máximo, clang-tidy (bugprone, analyzer), cppcheck, shellcheck |
| 3 | Lectura independiente | Cinco revisores que no conocen las conclusiones de los demás, uno por zona |
| 4 | Lectores de formatos | libFuzzer con ASan y UBSan en zip, epub, mobi, fb2, PDF, rar y cómics. Tiempo y memoria acotados |
| 5 | Textos y nombres | Pruebas de propiedades con entradas al azar: nombres, autores, fechas, idiomas, búsqueda |
| 6 | Identidad de los ficheros | Un modelo que hace operaciones al azar en el disco (mover, copiar, borrar, desmontar, quitar permisos) y compara el catálogo con lo que tiene que decir. Reglas 3, 4 y 5 |
| 7 | Solo lectura | strace: ni una apertura para escribir, ni un fichero creado, dentro de una colección, con todos los formatos y con Calibre |
| 8 | Correcciones y deshacer | `everythingCanBeUndone` con 600 semillas, más coherencia del índice y de las claves ajenas tras cada paso |
| 9 | Cierres inesperados | `kill -9` al azar mientras escanea, corrige, migra y copia. NF-8 |
| 10 | Migraciones y copias | Una copia de un catálogo de verdad de la versión 1; disco lleno; sin permisos; dos procesos a la vez |
| 11 | Hilos | TSan y helgrind en `Library`, `Scanner` y `CoverLoader`; cerrar a mitad de cada cosa |
| 12 | Ventana | Teclado, idiomas, letra y portadas extremas, 4K, diálogos con muchos datos, tema oscuro. NF-7 |
| 13 | Portadas | Caché estropeada o sin permisos, imágenes enormes o falsas, memoria |
| 14 | Línea de órdenes | Argumentos que faltan o sobran, códigos de salida, salida a una tubería cerrada |
| 15 | Rendimiento | Cien mil libros y casos degenerados: muchos idénticos, movidos, en una carpeta, de un autor. NF-1 a NF-7 |
| 16 | Windows | Compilar con MinGW en un contenedor de Fedora y pasar las pruebas con Wine |
| 17 | Paquetes | Instaladores y desinstaladores de Linux y Windows, licencias |
| 18 | Especificaciones | Requisito por requisito: hecho, probado, o no |
| 19 | Textos | Traducciones, plurales, separadores de miles, frases que no se entienden |
| 20 | Privacidad | Cruzar todo lo que hay en la rama con un catálogo de verdad (regla 9) |
| 21 | Cierre | Todas las pruebas otra vez, en Debian 12, asan y Windows; instalador nuevo; informe |

## Resultados

Acabada el mismo día. Se han encontrado unos ciento cincuenta fallos: 24 de gravedad 1, 41 de gravedad 2, y
el resto de 3 y 4. Están arreglados todos menos lo que se dice en «Para decidir» y en «Lo que queda». Casi
todos los arreglos llevan su prueba, y las principales se han visto fallar al romper el arreglo a propósito. No
la llevan los que aquí no se pueden reproducir (las rutas de red y el Explorador de Windows, `libros.iss`, los
`fsync`), ni la orientación EXIF, ni el tope de memoria de los fb2; y la de los JPEG de miles de barridos no
distingue si el tope está.

### Los que perdían datos o tocaban lo que no debían

- **Correcciones perdidas o en otro libro**: si el fichero no se podía leer un momento (disco, red, permisos),
  si se movía entre colecciones a la vez que otro ocupaba su sitio, si la carpeta se desconectaba a mitad del
  escaneo, si dos programas escaneaban a la vez, o si se cerraba el programa con cambios sin guardar.
- **La ventana actuaba sobre otro libro** que el que enseñaba, con Control y clic o Control y las flechas. Un
  refresco cambiaba lo elegido. Control+Z mantenido lo deshacía todo.
- **Copias de seguridad**: recuperar dos veces pisaba el catálogo apartado; con el reloj atrasado se borraba
  la copia recién hecha; un cierre a destiempo dejaba un catálogo vacío.
- **Recortar la caché** borraba fotos si se ponía la caché en una carpeta con fotos. **Abrir** como catálogo
  una base de datos ajena escribía en ella. El **instalador** borraba lo que el usuario guardase en la carpeta.
- **Un epub de unos cientos de octetos**, con un XML muy anidado, tiraba el programa en cada arranque.

### Punto por punto

| | Resultado |
| --- | --- |
| 1 | Cobertura del 92 %. No probaban nada la línea de órdenes (ya tiene pruebas) ni `main.cpp` |
| 2 | gcc, clang, clang-tidy, cppcheck y shellcheck: sin avisos que sean fallos |
| 3 | Cinco revisores; de ahí salen casi todos los fallos |
| 4 | 9,7 millones de entradas con ASan y UBSan, la mitad ya con los arreglos: ningún acceso indebido |
| 5 | Propiedades con entradas al azar de textos, nombres, fechas y búsqueda: arreglado lo que salió |
| 6 | El modelo aleatorio, con 410 semillas en total (28 000 escaneos): ninguna diferencia |
| 7 | strace: ninguna escritura, ni fichero creado, en la colección. Repetido con el paquete final |
| 8 | Deshacer, con 600 semillas: exacto |
| 9 | Muerto en cada operación de disco al escanear, copiar y recuperar (207 pasos): nunca se pierde nada |
| 10 | Migración 3 (nueva) probada con copias de catálogos de verdad de las versiones 1 y 2 |
| 11 | TSan: ninguna carrera propia. Los avisos que da son de Qt, que no está compilado con él |
| 12 | Con 104 000 libros casi nada para la ventana más de 80 ms; lo peor, 103 (abrir Autores, y elegir 50 000 libros en 25 trozos). Ningún atajo repetido, en los dos idiomas. Corregir cabe con letra de 32 puntos |
| 13 | Caché estropeada, o un fichero donde tendría que ir la carpeta: las portadas salen igual. Imágenes hostiles, acotadas |
| 14 | Toda orden mal escrita se rechaza antes de abrir nada; códigos de salida; `/dev/full`; interrupción |
| 15 | 100 000 libros inventados: búsqueda, 20 ms; escanear, 5 300 ficheros por segundo; reescaneo, 1,4 s; repetidos, 0,4 s; 133 MB con la ventana abierta |
| 16 | Compila con MinGW y pasan las 13 pruebas con Wine, también las de la ventana; se saltan 15 casos, casi todos de permisos, que Wine no imita. Un catálogo pasa de Linux a Windows y vuelve |
| 17 | Paquete e instalador de Linux probados en Debian 12 y Fedora 43. El de Windows no se ha podido hacer aquí |
| 18 | Requisito por requisito: todo lo de las fases 1, 2, 3 y 5 está. B-5, B-6 y NF-2, descartados con la fase 4 |
| 19 | Los 341 textos, traducidos y con las mismas marcas que el original. «catalog» en todo el inglés |
| 20 | Cruzado con una copia de un catálogo de verdad: solo coinciden frases corrientes y los autores de las especificaciones. Un nombre de ejemplo empezaba como el de un autor de verdad: se ha cambiado |
| 21 | Las pruebas pasan en debug, asan, release, Debian 12 (Qt 6.4) y MinGW con Wine |

### Para decidir (Manuel)

1. **Un nombre que se reutiliza.** Se borra `a.epub`, se escanea, y después se pone otro libro con ese mismo
   nombre: hereda las correcciones del que había. Con la regla «la identidad es la huella» no debería; pero así
   también se conserva lo corregido cuando se sustituye un libro por una versión mejor.
2. **Otro disco en el mismo sitio.** Si al escanear faltan todos los libros pero hay otros, ¿es otro disco (no
   disponibles) o se han borrado (desaparecidos)? Ahora, lo segundo.
3. **Rehacer.** Se puede deshacer, pero no rehacer lo deshecho.
4. **El código fuente.** Con la GPL, quien recibe el paquete tiene que poder conseguirlo: falta decir dónde.
5. **Movido y sustituido a la vez entre dos colecciones**, si se escanea antes la de origen: su corrección se
   queda en el sitio. Arreglarlo exige mirar las dos colecciones antes de decidir nada.

### Lo que queda sin comprobar

- El instalador de Windows y la compilación con MSVC: solo se pueden hacer en la compilación remota, que no se
  ha lanzado. El código para Windows nuevo (enlaces a carpetas, identidad de las carpetas, el Explorador) se ha
  probado con Wine, no con Windows.
- Con 20 000 etiquetas, cada letra que se escribe en el filtro de etiquetas tarda 130 ms (NF-7 pide 100).
- Corregir o agrupar 100 000 libros de una vez tarda unos 20 s; si se cierra el programa, acaba de guardarlo
  antes de terminar.
- Un disco, una red o un escritorio de verdad: se han simulado.
