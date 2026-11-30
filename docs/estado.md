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
  responde con señales, desde tres hilos con su propia conexión.
- **El modelo de la lista** recibe todos los resultados como números y pide los datos de cada
  libro, y su portada, cuando se van a pintar.
- **Las portadas** se guardan en la caché por huella de contenido, y la caché se recorta al
  arrancar si pasa de 500 MB. Solo se decodifican JPEG, PNG, GIF, WebP y BMP, reconocidos por el
  programa y no por los complementos de Qt.
- NF-3 y NF-7 medidos con una colección de tamaño parecido al de diseño: lista a la vista en
  menos de una décima de segundo, y la interfaz nunca bloqueada más de 25 ms.

Falta de lo que piden las especificaciones, y va en las fases 3 a 5: editar metadatos, agrupar
formatos y duplicados, filtros de mantenimiento, búsquedas guardadas (B-8), deshacer, texto
completo, instaladores, copias automáticas y exportación.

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

Estado de lectura, valoración y notas; escribir metadatos en el epub; licencia.

## Límites conocidos

- Un fichero que cambia sin que cambien su tamaño ni su fecha no se nota (es como lo define
  E-3).
- Con el nombre del fichero como única fuente puede salir el título y el autor cambiados,
  sobre todo en nombres «Autor - Título» sin nada que lo aclare.

## Siguiente: fase 3, metadatos
