# Libros — Especificaciones iniciales

30 de noviembre de 2026

## 1. Objetivo y alcance

Libros es una aplicación de escritorio en C++ que cataloga varias colecciones de libros electrónicos y permite encontrarlos al instante, sin modificar nunca los ficheros del usuario. Solo quita los que él mande quitar: repetidos (E-6) o con algún problema (E-8).

La primera versión incluye:

- Escaneo de directorios y mantenimiento incremental del catálogo.
- Extracción de metadatos y portadas, con epub como formato principal.
- Búsqueda por metadatos y, opcionalmente, por texto completo.
- Apertura del libro con el lector que el usuario tenga instalado.

Quedan fuera de la primera versión:

- Reorganización de directorios (mover o renombrar ficheros). Se pospone a una fase posterior; véase la sección 11.
- Conversión entre formatos, salvo pasar libros a EPUB con Calibre, si el usuario lo tiene instalado. Los convertidos se guardan en una colección propia (E-11).
- Lector integrado.
- Sincronización con dispositivos y descarga de metadatos desde Internet.
- Eliminación de DRM, que no se contempla en ninguna fase.

## 2. Usuarios y plataformas

El usuario de referencia no tiene conocimientos de informática: sabe en qué carpeta están sus libros y poco más. Toda decisión de diseño se contrasta con ese perfil.

| Condición | Valor de diseño |
| --- | --- |
| Sistemas operativos | Windows 10 y 11 (64 bits); Linux de escritorio (64 bits) |
| Tamaño del catálogo | Hasta 100 000 ficheros repartidos en varias colecciones |
| Ubicación de las colecciones | Disco local, disco externo y carpeta de red |
| Idioma de la interfaz | Español e inglés, con textos traducibles desde el inicio |
| Conexión a Internet | No necesaria para ninguna función |

## 3. Conceptos

El catálogo distingue el libro como obra del fichero que lo contiene, para poder agrupar formatos y detectar duplicados.

| Concepto | Definición |
| --- | --- |
| Colección | Carpeta raíz que el usuario añade al programa, con un nombre propio. Todo lo que cuelga de ella pertenece a la colección. |
| Fichero | Un archivo de libro dentro de una colección. Se identifica por su huella de contenido, no por su ruta. |
| Edición | Una versión concreta de una obra: un idioma, una traducción, una editorial. Agrupa los ficheros que la contienen en distintos formatos. |
| Obra | El libro en abstracto. Agrupa sus ediciones. |
| Autor | Persona con un nombre canónico y una lista de alias. |
| Serie | Conjunto ordenado de obras; cada obra tiene una posición en la serie. |
| Etiqueta | Palabra clave libre asignada a una obra, extraída del fichero o puesta por el usuario. |

En la interfaz el usuario solo ve "libros", "autores" y "colecciones". La distinción entre obra, edición y fichero es interna y aflora únicamente como "este libro está en 2 formatos" o "posible duplicado".

## 4. Escaneo de directorios

El escaneo recorre las colecciones en segundo plano y deja el catálogo al día sin bloquear la interfaz ni tocar los ficheros.

- **E-1. Recorrido recursivo.** Se recorre cada colección completa y se reconocen los ficheros por extensión y por firma de contenido.
- **E-2. Formatos.** Epub con soporte completo. PDF, mobi, azw3, fb2 y cbz con soporte básico: se catalogan con los metadatos que el lector de formato pueda extraer, o solo con el nombre de fichero.
- **E-3. Incremental.** Un reescaneo solo procesa altas, bajas y ficheros cuyo tamaño o fecha de modificación hayan cambiado.
- **E-4. Huella de contenido.** Cada fichero tiene una huella rápida (tamaño más los bloques inicial y final). La huella completa solo se calcula cuando dos ficheros coinciden en la rápida.
- **E-5. Movimientos.** Un fichero que desaparece de una ruta y aparece en otra con la misma huella se trata como movido: conserva sus metadatos corregidos y sus etiquetas.
- **E-6. Duplicados.** Los ficheros con la misma huella completa se marcan como duplicados exactos. El programa los muestra; no borra ninguno por su cuenta. Si el usuario lo pide, quita los que sobran de un libro repetido: los que están en los formatos que él diga, si el libro está también en otro; los del mismo formato, menos el que tiene portada o el más grande; o los idénticos, menos uno. Antes enseña cuáles y pide confirmación, y de cada libro queda siempre al menos un fichero. Van a la papelera del sistema; donde no la haya, se borran del todo, avisando antes.
- **E-7. Segundo plano.** El escaneo muestra progreso, se puede cancelar y se reanuda donde se quedó. Los libros aparecen en la lista según se van encontrando.
- **E-8. Tolerancia a fallos.** Un fichero ilegible, corrupto o protegido se anota en un informe y el escaneo continúa. Desde ese informe el usuario puede quitarlos según lo que les pase: los vacíos, los estropeados, los protegidos contra copia y los que no corresponden a su tipo; todos los de un mismo problema, o de uno en uno. No se ofrece cuando lo que falla es el disco, un permiso, una carpeta o un nombre, porque el libro puede estar bien. Se confirman y van a la papelera como los repetidos (E-6).
- **E-9. Colecciones no disponibles.** Si la carpeta raíz no es accesible, sus libros siguen en el catálogo marcados como no disponibles. Nunca se interpretan como borrados.
- **E-10. Disparo.** Se escanea al añadir una colección, al arrancar el programa y cuando el usuario pulsa "Actualizar". No hay vigilancia continua de ficheros.
- **E-11. Solo lectura.** El escaneo abre los ficheros en modo lectura y no crea nada dentro de las colecciones. Lo único que las cambia es quitar repetidos (E-6) o ficheros con algún problema (E-8). La única en la que se añade algo es la de los libros convertidos a EPUB, que hace el programa en una carpeta aparte: en ella se guardan los que el usuario manda convertir, sin sustituir ninguno.

## 5. Metadatos

Los metadatos se extraen del fichero, pero las correcciones del usuario viven en el catálogo y siempre prevalecen.

- **M-1. Extracción del epub.** Del fichero OPF se leen título, autores, serie y posición, idioma, ISBN, editorial, fecha de publicación, descripción, etiquetas y portada. Se admiten epub 2 y epub 3.
- **M-2. Respaldo.** Si faltan metadatos, el título y el autor se deducen del nombre del fichero y de su carpeta, y el libro se marca como "datos incompletos".
- **M-3. Dos capas.** Se guardan por separado el valor extraído y el valor corregido por el usuario. Un reescaneo actualiza el primero y nunca pisa el segundo.
- **M-4. Edición manual.** El usuario puede corregir cualquier campo de un libro o de varios a la vez.
- **M-5. Autores.** Los nombres se normalizan: "Asimov, Isaac" e "Isaac Asimov" son el mismo autor. El usuario puede fusionar dos autores y la fusión se conserva como alias.
- **M-6. Agrupación.** Los ficheros con el mismo ISBN, o con título y autores coincidentes tras normalizar, se proponen como la misma obra. La propuesta es reversible.
- **M-7. Portadas.** Se extrae la portada y se guarda una miniatura en la caché del programa. Si no hay portada, se genera una con el título y el autor.
- **M-8. Sin escritura.** En la primera versión los metadatos corregidos no se escriben de vuelta en los ficheros.

## 6. Búsqueda

Una sola caja de búsqueda devuelve resultados mientras se escribe, sobre todas las colecciones a la vez.

- **B-1. Caja única.** El texto escrito se busca en título, autor, serie, etiquetas, editorial e ISBN, sin sintaxis especial.
- **B-2. Tolerancia.** No se distinguen mayúsculas ni tildes, y se admiten palabras incompletas: "garcia marq" encuentra a García Márquez.
- **B-3. Filtros.** Un panel opcional acota por colección, autor, serie, idioma, formato, etiqueta y año.
- **B-4. Ordenación.** Por título, autor, serie, fecha de publicación y fecha de incorporación al catálogo.
- **B-5. Texto completo.** Búsqueda dentro del contenido de los epub. El índice se construye en segundo plano después del escaneo de metadatos y se puede desactivar por colección.
- **B-6. Resultados de texto completo.** Cada resultado muestra el fragmento donde aparece la coincidencia.
- **B-7. Filtros de mantenimiento.** Sin portada, sin autor, sin idioma, datos incompletos, duplicados exactos y duplicados probables.
- **B-8. Búsquedas guardadas.** El usuario puede guardar una combinación de texto y filtros con un nombre.

## 7. Interfaz de usuario

La interfaz debe poder usarse sin leer ninguna ayuda y sin tomar ninguna decisión técnica.

- **I-1. Primer arranque.** Una sola pantalla con un botón: "Añadir carpeta de libros". No se pregunta dónde guardar el catálogo ni ninguna otra opción.
- **I-2. Ventana principal.** Caja de búsqueda arriba, lista de libros en el centro (vista de portadas o de tabla) y panel lateral con colecciones y filtros.
- **I-3. Ficha del libro.** Portada, metadatos, formatos disponibles, y los botones "Abrir" y "Mostrar en carpeta".
- **I-4. Apertura.** "Abrir" lanza el fichero con la aplicación asociada en el sistema.
- **I-5. Mensajes.** Sin códigos de error, rutas largas ni términos técnicos. Ejemplo: "No se han podido leer 12 libros. Ver lista".
- **I-6. Nada destructivo.** Ninguna acción de la interfaz borra, mueve ni modifica ficheros de libros, con una sola excepción: quitar los que el usuario elija, repetidos (E-6) o con algún problema (E-8). "Quitar colección" elimina solo sus datos del catálogo y lo dice expresamente.
- **I-7. Deshacer.** Las ediciones de metadatos, fusiones de autores y agrupaciones se pueden deshacer. Quitar ficheros, también, mientras los ficheros sigan en la papelera; lo borrado del todo, no.
- **I-8. Accesibilidad.** Tamaño de letra ajustable, manejo completo con teclado y respeto del tema claro u oscuro del sistema.
- **I-9. Opciones avanzadas.** Todo lo que no sea imprescindible queda en un diálogo de preferencias aparte, con valores por defecto válidos.

## 8. Requisitos no funcionales

Los objetivos de rendimiento se fijan para un catálogo de 50 000 libros en un disco SSD local; son valores de partida que hay que validar con un prototipo.

| Id | Requisito | Objetivo |
| --- | --- | --- |
| NF-1 | Respuesta de la búsqueda por metadatos | Menos de 100 ms |
| NF-2 | Respuesta de la búsqueda de texto completo | Menos de 1 s |
| NF-3 | Arranque hasta ventana utilizable | Menos de 2 s |
| NF-4 | Primer escaneo de metadatos | Al menos 100 ficheros por segundo |
| NF-5 | Reescaneo sin cambios | Menos de 30 s |
| NF-6 | Memoria en uso normal | Menos de 500 MB |
| NF-7 | Bloqueo de la interfaz | Ninguna operación la bloquea más de 100 ms |

Integridad de los datos:

- **NF-8.** Un cierre inesperado durante un escaneo no corrompe el catálogo.
- **NF-9.** Se hace copia de seguridad automática del catálogo, con rotación de las últimas copias, sin intervención del usuario.
- **NF-10.** El catálogo se puede exportar a CSV y a JSON.

Portabilidad:

- **NF-11.** Las rutas se guardan relativas a la raíz de su colección, de modo que un cambio de letra de unidad o de punto de montaje solo exige indicar de nuevo la raíz.
- **NF-12.** Se admiten nombres de fichero con cualquier carácter Unicode y rutas de más de 260 caracteres en Windows.
- **NF-13.** Los nombres se comparan normalizados (NFC) y sin distinguir mayúsculas, para que el mismo catálogo se comporte igual en ambos sistemas.
- **NF-14.** El mismo fichero de catálogo se puede abrir en Windows y en Linux.

Distribución:

- **NF-15.** Instalador único en Windows y paquete autocontenido en Linux, sin dependencias que el usuario deba instalar aparte.

## 9. Arquitectura y tecnología

El núcleo es una biblioteca sin interfaz gráfica; la aplicación de escritorio y la herramienta de línea de órdenes son dos clientes de esa biblioteca.

```mermaid
flowchart TD
    app["Aplicación de escritorio<br/>Qt 6: primer arranque, lista de libros, búsqueda, ficha"]
    cli["Línea de órdenes<br/>Pruebas y automatización"]

    subgraph nucleo["Núcleo: biblioteca C++ sin interfaz gráfica"]
        escaner["Escáner<br/>Recorre colecciones, calcula huellas, detecta cambios"]
        metadatos["Metadatos<br/>Normaliza autores, agrupa obras, guarda correcciones"]
        busqueda["Búsqueda<br/>Consulta por metadatos y por texto completo"]
        lectores["Lectores de formato<br/>Un módulo por formato: epub, PDF, mobi, azw3, fb2, cbz"]
        almacen["Almacén<br/>Único componente que ejecuta SQL: SQLite en modo WAL y FTS5<br/>Transacciones, migraciones, copias de seguridad"]
    end

    colecciones[("Colecciones<br/>Ficheros de libros del usuario")]
    catalogo[("Catálogo y caché<br/>Un fichero SQLite y las miniaturas de portadas, fuera de las colecciones")]

    app --> nucleo
    cli --> nucleo
    escaner --> lectores
    escaner --> metadatos
    metadatos --> almacen
    busqueda --> almacen
    lectores -- solo lectura --> colecciones
    almacen -- lee y escribe --> catalogo
```

Las flechas indican quién usa a quién. Los ficheros de libros solo se leen, salvo al quitar los que manda el usuario (E-6, E-8); todo lo que el programa escribe va al catálogo y a la caché.

Reglas de dependencia:

- La interfaz solo habla con el núcleo; nunca accede a la base de datos ni a los ficheros de libros.
- El núcleo no conoce ningún formato concreto: trabaja contra una interfaz de lector de formato, y cada formato es un módulo que la implementa.
- Solo el almacén ejecuta SQL.
- El trabajo largo (escaneo, indexado) corre en hilos del núcleo y notifica el progreso por eventos; la interfaz nunca espera.

| Aspecto | Propuesta |
| --- | --- |
| Lenguaje | C++20 |
| Construcción | CMake |
| Interfaz gráfica | Qt 6 (Widgets, modelo/vista) |
| Catálogo | SQLite en modo WAL, un único fichero |
| Búsqueda | SQLite FTS5, con normalización de tildes y mayúsculas |
| Lectura de epub | Biblioteca zip más analizador XML |
| Huella de contenido | Función hash rápida no criptográfica |
| Pruebas | Pruebas unitarias del núcleo sobre un corpus de epub de ejemplo, incluidos ficheros defectuosos |
| Ubicación de datos | Directorio estándar de datos de aplicación de cada sistema; caché de portadas en el directorio estándar de caché |

## 10. Modelo de datos

El esquema es la decisión más cara de cambiar, así que se fija antes de escribir el escáner. Tablas principales:

| Tabla | Contenido | Campos clave |
| --- | --- | --- |
| coleccion | Carpetas raíz añadidas por el usuario | nombre, ruta raíz, disponible, texto completo activado |
| fichero | Un archivo de libro | colección, ruta relativa, formato, tamaño, fecha de modificación, huella rápida, huella completa, edición, estado |
| edicion | Versión concreta de una obra | obra, idioma, editorial, fecha, ISBN |
| obra | El libro en abstracto | título, título de ordenación, descripción, serie, posición en la serie |
| autor | Persona | nombre canónico, nombre de ordenación |
| autor_alias | Variantes del nombre de un autor | autor, alias normalizado |
| obra_autor | Relación obra-autor | obra, autor, papel (autor, traductor, ilustrador), orden |
| serie | Serie de obras | nombre |
| etiqueta, obra_etiqueta | Etiquetas y su asignación | nombre; obra, etiqueta, origen |
| metadato_extraido | Valores leídos del fichero, sin corregir | fichero, campo, valor |
| incidencia | Ficheros que no se pudieron leer | fichero, tipo de problema, fecha |
| historial | Operaciones deshacibles | fecha, tipo, datos para revertir |
| indice_metadatos, indice_texto | Índices FTS5 | obra; fichero, capítulo, texto |

Decisiones del esquema:

- El estado de un fichero es uno de: presente, no disponible, desaparecido, ilegible.
- Los campos de obra y edición guardan el valor vigente; `metadato_extraido` conserva lo que decía el fichero, y una marca por campo indica si el usuario lo ha corregido.
- El esquema lleva número de versión y las migraciones se aplican al arrancar, tras una copia de seguridad.

## 11. Fases de desarrollo

Cada fase termina con algo ejecutable y probado en Windows y en Linux.

1. **Núcleo y línea de órdenes.** Esquema de datos, lector de epub, escáner incremental con huellas y búsqueda por metadatos. Sirve para validar los objetivos NF-1, NF-4 y NF-5 con una colección real.
2. **Aplicación mínima.** Primer arranque, añadir colección, escaneo en segundo plano con progreso, lista de libros, caja de búsqueda, ficha y "Abrir".
3. **Metadatos.** Edición manual, normalización y fusión de autores, agrupación en obras, duplicados, filtros de mantenimiento y deshacer.
4. **Texto completo.** Indexado en segundo plano y resultados con fragmento.
5. **Otros formatos y distribución.** Lectores básicos de PDF, mobi, azw3, fb2 y cbz; instaladores; copias de seguridad automáticas; exportación.
6. **Organización de directorios (opcional).** Solo si tras usar las fases anteriores sigue haciendo falta. Requisitos mínimos: plantilla de rutas configurable, simulación previa con la lista completa de movimientos, registro de cada operación y deshacer.

## 12. Cuestiones abiertas

- [ ] ¿El núcleo usa solo C++ estándar o puede depender de QtCore? Lo segundo simplifica rutas, Unicode e hilos, pero ata el núcleo a Qt.
- [ ] ¿Hay un catálogo único para todas las colecciones o uno por colección, guardado junto a ella? Lo segundo permite llevar la colección con su catálogo en un disco externo, pero contradice E-11.
- [ ] ¿Las colecciones pueden anidarse o solaparse? La propuesta es prohibirlo.
- [ ] ¿Los ficheros comprimidos (zip o rar con libros dentro) se exploran o se ignoran?
- [ ] ¿Qué se hace con un fichero que lleva tiempo desaparecido: se conserva indefinidamente o se propone limpiarlo?
- [ ] ¿Se necesita estado de lectura, valoración o notas por libro? No están en el modelo de datos.
- [ ] ¿Se quiere escribir los metadatos corregidos de vuelta en el epub en alguna fase?
- [ ] Licencia del proyecto y, en consecuencia, de las bibliotecas admisibles.
- [ ] Tamaño admisible del índice de texto completo; hay que medirlo con una colección real en la fase 4.
