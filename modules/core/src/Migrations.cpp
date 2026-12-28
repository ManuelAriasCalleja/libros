#include "libros/Migrations.hpp"

namespace libros {

namespace {

// Cuerpo de disparador: pone al día `visible` en las obras que dé la consulta.
QString refreshVisible(const QString &works)
{
    return QStringLiteral("UPDATE obra SET visible = EXISTS (SELECT 1 FROM edicion e "
                          "JOIN fichero f ON f.edicion = e.id "
                          "WHERE e.obra = obra.id AND f.estado <> 'desaparecido') "
                          "WHERE id IN (%1); END")
        .arg(works);
}

} // namespace

const QList<Migration> &builtInMigrations()
{
    static const QList<Migration> migrations {
        { 1, QStringLiteral("esquema inicial"),
            {
                // Las rutas de los ficheros son relativas a `raiz` (NF-11): si cambia la
                // letra de la unidad, basta con cambiar esta fila.
                QStringLiteral(R"(CREATE TABLE coleccion (
                    id             INTEGER PRIMARY KEY,
                    nombre         TEXT NOT NULL CHECK (nombre <> ''),
                    nombre_clave   TEXT NOT NULL UNIQUE,
                    raiz           TEXT NOT NULL,
                    raiz_clave     TEXT NOT NULL UNIQUE,
                    disponible     INTEGER NOT NULL DEFAULT 1 CHECK (disponible IN (0, 1)),
                    texto_completo INTEGER NOT NULL DEFAULT 1 CHECK (texto_completo IN (0, 1)),
                    creada         TEXT NOT NULL,
                    ultimo_escaneo TEXT
                ) STRICT)"),

                QStringLiteral(R"(CREATE TABLE serie (
                    id     INTEGER PRIMARY KEY,
                    nombre TEXT NOT NULL,
                    clave  TEXT NOT NULL UNIQUE
                ) STRICT)"),

                // Los campos de `obra` y de `edicion` guardan el valor vigente; lo que decía
                // el fichero está en `metadato_extraido`, y en `correccion` qué campos ha
                // corregido el usuario y no debe pisar ningún reescaneo (M-3).
                //
                // Los campos *_orden y `visible` se podrían deducir, pero calcularlos para
                // 50 000 obras en cada pulsación no cabe en los 100 ms de NF-1. `visible`
                // (algún fichero no ha desaparecido) lo mantienen los disparadores de más
                // abajo. La descripción va la última: es larga, y así lo demás se lee sin
                // pasar por ella.
                QStringLiteral(R"(CREATE TABLE obra (
                    id               INTEGER PRIMARY KEY,
                    titulo           TEXT NOT NULL,
                    visible          INTEGER NOT NULL DEFAULT 0 CHECK (visible IN (0, 1)),
                    titulo_orden     TEXT NOT NULL,
                    autor_orden      TEXT NOT NULL DEFAULT '',
                    serie_orden      TEXT,
                    fecha_orden      TEXT NOT NULL DEFAULT '',
                    incorporada      TEXT NOT NULL,
                    serie            INTEGER REFERENCES serie (id) ON DELETE SET NULL,
                    posicion_serie   REAL,
                    datos_incompletos INTEGER NOT NULL DEFAULT 0 CHECK (datos_incompletos IN (0, 1)),
                    descripcion      TEXT NOT NULL DEFAULT ''
                ) STRICT)"),
                QStringLiteral("CREATE INDEX obra_por_titulo ON obra (visible, titulo_orden, id)"),
                QStringLiteral("CREATE INDEX obra_por_autor ON obra (visible, autor_orden, titulo_orden, id)"),
                QStringLiteral("CREATE INDEX obra_por_serie ON obra "
                               "(visible, serie_orden IS NULL, serie_orden, posicion_serie, titulo_orden, id)"),
                QStringLiteral("CREATE INDEX obra_por_fecha ON obra (visible, fecha_orden DESC, titulo_orden, id)"),
                QStringLiteral("CREATE INDEX obra_por_alta ON obra (visible, incorporada DESC, id DESC)"),
                QStringLiteral("CREATE INDEX obra_serie ON obra (serie)"),

                QStringLiteral(R"(CREATE TABLE edicion (
                    id        INTEGER PRIMARY KEY,
                    obra      INTEGER NOT NULL REFERENCES obra (id) ON DELETE CASCADE,
                    idioma    TEXT NOT NULL DEFAULT '',
                    editorial TEXT NOT NULL DEFAULT '',
                    fecha     TEXT NOT NULL DEFAULT '',
                    isbn      TEXT NOT NULL DEFAULT ''
                ) STRICT)"),
                QStringLiteral("CREATE INDEX edicion_obra ON edicion (obra)"),
                QStringLiteral("CREATE INDEX edicion_isbn ON edicion (isbn) WHERE isbn <> ''"),

                QStringLiteral(R"(CREATE TABLE correccion (
                    obra    INTEGER REFERENCES obra (id) ON DELETE CASCADE,
                    edicion INTEGER REFERENCES edicion (id) ON DELETE CASCADE,
                    campo   TEXT NOT NULL CHECK (campo IN ('titulo', 'autores', 'serie', 'descripcion',
                                                           'etiquetas', 'idioma', 'editorial', 'fecha', 'isbn')),
                    CHECK ((obra IS NULL) <> (edicion IS NULL))
                ) STRICT)"),
                QStringLiteral("CREATE UNIQUE INDEX correccion_obra ON correccion (obra, campo) "
                               "WHERE obra IS NOT NULL"),
                QStringLiteral("CREATE UNIQUE INDEX correccion_edicion ON correccion (edicion, campo) "
                               "WHERE edicion IS NOT NULL"),

                // La ruta se compara por `ruta_clave` (NFC y sin mayúsculas, NF-13); `ruta`
                // conserva la forma exacta que tiene en el disco, que es con la que se abre.
                // `accesible` es 0 cuando la carpeta que lo contiene no se ha podido mirar.
                // `reintentar` es 1 cuando no se pudo leer por algo pasajero. `firma_externa`
                // cambia cuando cambia lo que dice de él otro programa (Calibre); 0 si nada.
                QStringLiteral(R"(CREATE TABLE fichero (
                    id                INTEGER PRIMARY KEY,
                    coleccion         INTEGER NOT NULL REFERENCES coleccion (id) ON DELETE CASCADE,
                    ruta              TEXT NOT NULL CHECK (ruta <> ''),
                    ruta_clave        TEXT NOT NULL,
                    formato           TEXT NOT NULL,
                    tamano            INTEGER NOT NULL,
                    modificado        INTEGER NOT NULL,
                    huella_rapida     INTEGER,
                    huella_completa   INTEGER,
                    edicion           INTEGER NOT NULL REFERENCES edicion (id),
                    estado            TEXT NOT NULL CHECK (estado IN ('presente', 'desaparecido', 'ilegible')),
                    accesible         INTEGER NOT NULL DEFAULT 1 CHECK (accesible IN (0, 1)),
                    reintentar        INTEGER NOT NULL DEFAULT 0 CHECK (reintentar IN (0, 1)),
                    desaparecido_desde TEXT,
                    version_lector    INTEGER NOT NULL,
                    firma_externa     INTEGER NOT NULL DEFAULT 0,
                    portada           TEXT NOT NULL DEFAULT '',
                    CHECK ((estado = 'desaparecido') = (desaparecido_desde IS NOT NULL)),
                    UNIQUE (coleccion, ruta_clave)
                ) STRICT)"),
                QStringLiteral("CREATE INDEX fichero_edicion ON fichero (edicion)"),
                QStringLiteral("CREATE INDEX fichero_huella ON fichero (huella_rapida, tamano)"),
                QStringLiteral("CREATE INDEX fichero_completa ON fichero (huella_completa, tamano) "
                               "WHERE huella_completa IS NOT NULL"),

                // El estado que ve el usuario. «No disponible» se deduce: guardarlo en cada
                // fichero obligaría a recordar aparte el estado que tenía antes.
                QStringLiteral(R"(CREATE VIEW fichero_estado AS
                    SELECT f.id, f.edicion, f.coleccion,
                           CASE WHEN f.estado = 'desaparecido' THEN 'desaparecido'
                                WHEN c.disponible = 0 OR f.accesible = 0 THEN 'no disponible'
                                ELSE f.estado END AS estado
                    FROM fichero f JOIN coleccion c ON c.id = f.coleccion)"),

                QStringLiteral("CREATE TRIGGER fichero_alta AFTER INSERT ON fichero BEGIN %1").arg(refreshVisible(
                    QStringLiteral("SELECT obra FROM edicion WHERE id = new.edicion"))),
                QStringLiteral("CREATE TRIGGER fichero_baja AFTER DELETE ON fichero BEGIN %1").arg(refreshVisible(
                    QStringLiteral("SELECT obra FROM edicion WHERE id = old.edicion"))),
                QStringLiteral("CREATE TRIGGER fichero_cambio AFTER UPDATE OF estado, edicion ON fichero "
                               "WHEN old.estado <> new.estado OR old.edicion <> new.edicion BEGIN %1")
                    .arg(refreshVisible(
                        QStringLiteral("SELECT obra FROM edicion WHERE id IN (old.edicion, new.edicion)"))),
                QStringLiteral("CREATE TRIGGER edicion_cambio AFTER UPDATE OF obra ON edicion "
                               "WHEN old.obra <> new.obra BEGIN %1")
                    .arg(refreshVisible(QStringLiteral("SELECT old.obra UNION SELECT new.obra"))),

                // Lo que decía cada fuente sobre el fichero, por separado: el propio fichero, y
                // Calibre si está en una de sus bibliotecas.
                QStringLiteral(R"(CREATE TABLE metadato_extraido (
                    fichero INTEGER NOT NULL REFERENCES fichero (id) ON DELETE CASCADE,
                    fuente  TEXT NOT NULL,
                    campo   TEXT NOT NULL,
                    orden   INTEGER NOT NULL DEFAULT 0,
                    valor   TEXT NOT NULL,
                    PRIMARY KEY (fichero, fuente, campo, orden)
                ) STRICT, WITHOUT ROWID)"),

                QStringLiteral(R"(CREATE TABLE autor (
                    id           INTEGER PRIMARY KEY,
                    nombre       TEXT NOT NULL,
                    nombre_orden TEXT NOT NULL
                ) STRICT)"),
                QStringLiteral("CREATE INDEX autor_orden ON autor (nombre_orden)"),
                // Todas las formas del nombre, incluida la principal. Al fusionar dos
                // autores, los alias de uno pasan al otro (M-5).
                QStringLiteral(R"(CREATE TABLE autor_alias (
                    clave TEXT NOT NULL PRIMARY KEY,
                    autor INTEGER NOT NULL REFERENCES autor (id) ON DELETE CASCADE
                ) STRICT, WITHOUT ROWID)"),
                QStringLiteral("CREATE INDEX autor_alias_autor ON autor_alias (autor)"),
                QStringLiteral(R"(CREATE TABLE obra_autor (
                    obra  INTEGER NOT NULL REFERENCES obra (id) ON DELETE CASCADE,
                    papel TEXT NOT NULL CHECK (papel IN ('autor', 'traductor', 'ilustrador')),
                    autor INTEGER NOT NULL REFERENCES autor (id),
                    orden INTEGER NOT NULL DEFAULT 0,
                    PRIMARY KEY (obra, papel, autor)
                ) STRICT, WITHOUT ROWID)"),
                QStringLiteral("CREATE INDEX obra_autor_autor ON obra_autor (autor)"),

                QStringLiteral(R"(CREATE TABLE etiqueta (
                    id     INTEGER PRIMARY KEY,
                    nombre TEXT NOT NULL,
                    clave  TEXT NOT NULL UNIQUE
                ) STRICT)"),
                QStringLiteral(R"(CREATE TABLE obra_etiqueta (
                    obra     INTEGER NOT NULL REFERENCES obra (id) ON DELETE CASCADE,
                    etiqueta INTEGER NOT NULL REFERENCES etiqueta (id),
                    origen   TEXT NOT NULL CHECK (origen IN ('fichero', 'usuario')),
                    PRIMARY KEY (obra, etiqueta)
                ) STRICT, WITHOUT ROWID)"),
                QStringLiteral("CREATE INDEX obra_etiqueta_etiqueta ON obra_etiqueta (etiqueta)"),

                // `fichero` es nulo cuando el problema es de una carpeta o de un nombre que
                // no llega a ser un fichero del catálogo.
                QStringLiteral(R"(CREATE TABLE incidencia (
                    id        INTEGER PRIMARY KEY,
                    coleccion INTEGER NOT NULL REFERENCES coleccion (id) ON DELETE CASCADE,
                    fichero   INTEGER REFERENCES fichero (id) ON DELETE CASCADE,
                    ruta      TEXT NOT NULL,
                    tipo      TEXT NOT NULL,
                    detalle   TEXT NOT NULL DEFAULT '',
                    fecha     TEXT NOT NULL
                ) STRICT)"),
                QStringLiteral("CREATE INDEX incidencia_fichero ON incidencia (fichero)"),
                QStringLiteral("CREATE INDEX incidencia_coleccion ON incidencia (coleccion)"),

                QStringLiteral(R"(CREATE TABLE historial (
                    id    INTEGER PRIMARY KEY,
                    fecha TEXT NOT NULL,
                    tipo  TEXT NOT NULL,
                    datos TEXT NOT NULL CHECK (json_valid(datos))
                ) STRICT)"),

                // El texto del índice entra ya normalizado por `fold`, así que el analizador
                // de FTS5 no tiene que saber nada de tildes. `rowid` es la obra y `contenido`,
                // los nombres de lo que hay dentro de los comprimidos.
                QStringLiteral(R"(CREATE VIRTUAL TABLE indice_metadatos USING fts5(
                    titulo, autores, serie, etiquetas, editorial, isbn, contenido,
                    tokenize = "unicode61 remove_diacritics 0", prefix = '1 2 3'))"),
                QStringLiteral("CREATE TRIGGER obra_borrada AFTER DELETE ON obra BEGIN "
                               "DELETE FROM indice_metadatos WHERE rowid = old.id; END"),
            } },

        { 2, QStringLiteral("correcciones, agrupación y búsquedas guardadas"),
            {
                // El fichero del que salen los datos de una obra que agrupa varios. Nulo: el
                // primero que se catalogó. Los índices son para que borrar un fichero o una obra
                // no obligue a recorrer la tabla entera buscando quién lo menciona.
                QStringLiteral("ALTER TABLE obra ADD COLUMN principal INTEGER "
                               "REFERENCES fichero (id) ON DELETE SET NULL"),
                QStringLiteral("CREATE INDEX obra_principal ON obra (principal)"),
                // Al agrupar, la obra de la que venía la edición: se queda vacía y sin verse, con
                // sus correcciones, por si se vuelve a separar.
                QStringLiteral("ALTER TABLE edicion ADD COLUMN obra_previa INTEGER "
                               "REFERENCES obra (id) ON DELETE SET NULL"),
                QStringLiteral("CREATE INDEX edicion_previa ON edicion (obra_previa)"),
                // «No son el mismo libro»: no se vuelve a proponer agruparlos.
                QStringLiteral(R"(CREATE TABLE distinto (
                    menor INTEGER NOT NULL REFERENCES obra (id) ON DELETE CASCADE,
                    mayor INTEGER NOT NULL REFERENCES obra (id) ON DELETE CASCADE,
                    PRIMARY KEY (menor, mayor),
                    CHECK (menor < mayor)
                ) STRICT, WITHOUT ROWID)"),
                QStringLiteral("CREATE INDEX distinto_mayor ON distinto (mayor)"),
                QStringLiteral(R"(CREATE TABLE busqueda_guardada (
                    id           INTEGER PRIMARY KEY,
                    nombre       TEXT NOT NULL CHECK (nombre <> ''),
                    nombre_clave TEXT NOT NULL UNIQUE,
                    datos        TEXT NOT NULL CHECK (json_valid(datos))
                ) STRICT)"),
                // La versión 0.1 guardaba la posición aunque no hubiera serie.
                QStringLiteral("UPDATE obra SET posicion_serie = NULL WHERE serie IS NULL"),
            } },

        // Además, al aplicarla se rehace `autor_orden`: ver `Store::migrate`.
        { 3, QStringLiteral("orden por autor, y grupos de libros distintos"),
            {
                // «No son el mismo libro», de muchos a la vez: con `distinto` harían falta todas las
                // parejas. Los de un mismo grupo son todos distintos entre sí.
                QStringLiteral(R"(CREATE TABLE distinto_grupo (
                    obra  INTEGER NOT NULL REFERENCES obra (id) ON DELETE CASCADE,
                    grupo INTEGER NOT NULL,
                    PRIMARY KEY (obra, grupo)
                ) STRICT, WITHOUT ROWID)"),
                QStringLiteral("CREATE INDEX distinto_grupo_grupo ON distinto_grupo (grupo)"),
            } },

        { 4, QStringLiteral("rehacer lo deshecho"),
            {
                // Lo último deshecho es lo primero que se rehace. `datos` dice qué se pidió, y no cómo quedó:
                // se vuelve a hacer sobre lo que haya.
                QStringLiteral(R"(CREATE TABLE deshecho (
                    id    INTEGER PRIMARY KEY,
                    fecha TEXT NOT NULL,
                    tipo  TEXT NOT NULL,
                    datos TEXT NOT NULL CHECK (json_valid(datos))
                ) STRICT)"),
            } },

        { 5, QStringLiteral("la colección de los libros convertidos"),
            {
                // La única en la que el programa guarda ficheros: los que convierte a petición del usuario (E-11).
                QStringLiteral("ALTER TABLE coleccion ADD COLUMN de_convertidos INTEGER NOT NULL DEFAULT 0 "
                               "CHECK (de_convertidos IN (0, 1))"),
            } },

        { 6, QStringLiteral("de qué libro es cada convertido"),
            {
                // Del original se guarda la huella, que es lo que no cambia. `carpeta` es como `coleccion.raiz_clave`: se
                // apunta al convertirlo, cuando la carpeta puede no ser todavía una colección.
                QStringLiteral(R"(CREATE TABLE convertido (
                    carpeta       TEXT NOT NULL,
                    nombre_clave  TEXT NOT NULL,
                    huella_rapida INTEGER NOT NULL,
                    tamano        INTEGER NOT NULL,
                    PRIMARY KEY (carpeta, nombre_clave)
                ) STRICT, WITHOUT ROWID)"),
                QStringLiteral("CREATE INDEX convertido_huella ON convertido (huella_rapida, tamano)"),
            } },

        { 7, QStringLiteral("los ficheros que se están quitando"),
            {
                // Solo tiene algo mientras se quitan, o si el programa murió antes de apuntarlos en `historial`.
                QStringLiteral(R"(CREATE TABLE quitando (
                    fichero  INTEGER PRIMARY KEY,
                    papelera TEXT NOT NULL,
                    datos    TEXT NOT NULL CHECK (json_valid(datos))
                ) STRICT)"),
            } },
    };
    return migrations;
}

} // namespace libros
