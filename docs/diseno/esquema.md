# Esquema del catálogo

El código es `modules/core/src/Migrations.cpp`. Es el de la sección 10 de las
especificaciones, con estas precisiones:

- **`no disponible` no se guarda.** Se deduce de `coleccion.disponible` y `fichero.accesible`
  en la vista `fichero_estado`. Así, al volver el disco, cada fichero recupera el estado que
  tenía.
- **`correccion (obra | edicion, campo)`** es la «marca por campo» de la sección 10. Las
  etiquetas tienen además su origen.
- **`obra.visible`, `titulo_orden`, `autor_orden`, `serie_orden` y `fecha_orden`** se podrían
  deducir; se guardan para cumplir NF-1. `visible` lo mantienen disparadores; los demás,
  `Store`. Al mover una edición o cambiar su idioma o su fecha hay que llamar a `updateSorts`: el artículo que se salta
  al ordenar es el del idioma, y del título ordenado depende también que se propongan los repetidos.
- **`metadato_extraido.fuente`** separa lo que dijo el propio fichero de lo que dijo Calibre.
  `fichero.firma_externa` cambia cuando cambia lo segundo, y entonces se vuelve a leer.
- **`autor_alias`** contiene todas las formas del nombre, también la principal: buscar un
  autor es buscar un alias, y fusionar dos autores es pasar los alias de uno al otro.
- **`incidencia.fichero`** puede ser nulo: hay problemas de carpetas, o de nombres, que no
  llegan a ser un fichero.
- **`indice_metadatos`** guarda el texto ya normalizado por `fold`, y lo mismo se le hace a la
  consulta; no depende de las tildes que conozca la versión de SQLite de cada sistema.
- **`indice_metadatos.contenido`** son los nombres de lo que hay dentro de los comprimidos.
- **`obra.principal`** es el fichero del que salen los datos de una obra que agrupa varios; sin
  él, el primero que se catalogó. **`edicion.obra_previa`** es de qué obra vino al agrupar, para
  poder separarla con las correcciones que tuviera.
- **`distinto`**: pares de obras que el usuario ha dicho que no son la misma.
- **`distinto_grupo`** (migración 3): lo mismo, de muchas obras a la vez; dos del mismo grupo son distintas.
- **`historial`** y **`deshecho`** (migración 4): lo que se puede deshacer y lo que se puede rehacer. De lo
  deshecho se guarda **lo que se pidió**, no cómo quedó: rehacer es volver a pedirlo, sobre lo que haya entonces.
- **`coleccion.de_convertidos`** (migración 5): es la de los libros convertidos a EPUB, la única en la que el programa
  guarda ficheros (E-11). Las que añade el usuario no lo son nunca, se llamen como se llamen. Deja de serlo
  si se le pone otra carpeta con otro nombre: podría tener libros del usuario.
- **`convertido`** (migración 6): de qué libro salió cada EPUB que ha hecho el programa. Por el nombre no se sabe: dos
  libros distintos pueden llamarse igual. El libro se reconoce por su huella y su tamaño, que no cambian si se mueve.
- **`quitando`** (migración 7): los ficheros que se están quitando ahora mismo. Se apunta cada uno en cuanto se va, y se
  vacía al apuntarlo todo en el historial. Si el programa se corta a la mitad, el siguiente escaneo lo acaba de apuntar
  (`finishInterruptedCleanup`), y se puede deshacer. Esta migración pone además al día `titulo_orden`.
- **Una obra sin ediciones** se ha agrupado en otra: no se ve, no se busca y no se corrige
  (`Store::isLive`), pero no se borra mientras alguna edición venga de ella.
- **`indice_texto`** no está: la búsqueda por contenido se descartó.
- **Las rutas** se guardan en la forma exacta del disco (`ruta`), que es con la que se abren,
  y se comparan por `ruta_clave` (NFC, sin mayúsculas).
- Las fechas de los ficheros van en milisegundos UTC, iguales en Windows y en Linux.
