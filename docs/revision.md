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

