#include "libros/Store.hpp"

#include "CatalogFile.hpp"
#include "SearchCache.hpp"
#include "libros/Backups.hpp"
#include "libros/Errors.hpp"
#include "libros/Hash.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QScopeGuard>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QVersionNumber>

namespace libros {

namespace {

Error sqlError(const QSqlError &error, const QString &sql = {})
{
    // El código puede llevar un detalle en los octetos de arriba: 261 también es «ocupado».
    const int code = error.nativeErrorCode().toInt() & 0xff;
    // SQLITE_BUSY y SQLITE_LOCKED: otro hilo, u otro programa, está escribiendo y no acaba.
    if (code == 5 || code == 6)
        return Error(QCoreApplication::translate(
                         "Store", "El programa está ocupado con los libros. Inténtalo dentro de un momento."),
            error.text(), Error::Kind::Busy);
    // SQLITE_CORRUPT y SQLITE_NOTADB.
    const Error::Kind kind = code == 11 || code == 26 ? Error::Kind::Damaged : Error::Kind::Other;
    return Error(QCoreApplication::translate("Store", "Ha fallado el catálogo de libros."),
        error.text() + QLatin1Char('\n') + sql, kind);
}

Error damagedCatalog(const QString &path)
{
    return Error(QCoreApplication::translate("Store", "El fichero no es un catálogo de Libros, o está estropeado."), path,
        Error::Kind::Damaged);
}

QString now() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODate); }

// Las cadenas vacías y las nulas son lo mismo para el catálogo, que no admite NULL en ellas.
QVariant text(const QString &s) { return s.isNull() ? QVariant(QStringLiteral("")) : QVariant(s); }
QVariant number(std::optional<double> n) { return n ? QVariant(*n) : QVariant(); }
QVariant integer(std::optional<quint64> n) { return n ? QVariant(static_cast<qint64>(*n)) : QVariant(); }

QString roleCode(Role role)
{
    switch (role) {
    case Role::Translator:
        return QStringLiteral("traductor");
    case Role::Illustrator:
        return QStringLiteral("ilustrador");
    case Role::Author:
        break;
    }
    return QStringLiteral("autor");
}

QString rootKey(const QString &root)
{
    QString key = pathKey(QDir::cleanPath(root));
    if (!key.endsWith(QLatin1Char('/')))
        key += QLatin1Char('/');
    return key;
}

} // namespace

Store::Store(const QString &path)
    : path_(path)
    , connectionName_(QStringLiteral("libros-") + QUuid::createUuid().toString(QUuid::WithoutBraces))
{
}

Store::~Store()
{
    statements_.clear();
    {
        QSqlDatabase db = QSqlDatabase::database(connectionName_, false);
        db.close();
    }
    QSqlDatabase::removeDatabase(connectionName_);
}

QString Store::defaultPath()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/catalogo.sqlite");
}

std::unique_ptr<Store> Store::open(const QString &path, const QList<Migration> &migrations)
{
    const QFileInfo info(path);
    const QString real = realCatalogPath(path);
    // Antes de nada, y sin abrirlo: al abrirla, SQLite escribe en la base de datos, aunque sea de otro.
    switch (inspectCatalog(real)) {
    case CatalogState::Foreign:
        throw Error(QCoreApplication::translate("Store", "El fichero no es un catálogo de Libros."), real);
    case CatalogState::Empty:
        // Uno vacío es el de un programa que se cerró nada más empezar; pero si hay copias, es que se
        // ha vaciado, y si no se llama como un catálogo, es otra cosa.
        if (Backups(path).hasAny() || info.suffix().compare(QLatin1String("sqlite"), Qt::CaseInsensitive) != 0)
            throw damagedCatalog(real);
        break;
    case CatalogState::Unknown:
        throw damagedCatalog(real);
    case CatalogState::Missing:
    case CatalogState::Catalog:
        break;
    }
    if (!QDir().mkpath(QFileInfo(real).absolutePath()))
        throw Error(QCoreApplication::translate("Store", "No se puede crear la carpeta del catálogo."), info.absolutePath());

    // Mientras se abre, nadie lo cambia por una copia; y las migraciones, de una en una también entre
    // programas: la ventana y la línea de órdenes pueden abrirse a la vez justo después de actualizar.
    QLockFile lock(catalogLockPath(real));
    if (!acquireLock(lock, 120'000) && lock.error() == QLockFile::LockFailedError)
        throw Error(QCoreApplication::translate("Store", "Otro programa está actualizando el catálogo. Inténtalo dentro de un momento."),
            lock.fileName(), Error::Kind::Busy);

    std::unique_ptr<Store> store(new Store(info.absoluteFilePath()));
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), store->connectionName_);
        db.setDatabaseName(store->path_);
        if (!db.open())
            throw Error(QCoreApplication::translate("Store", "No se puede abrir el catálogo de libros."), db.lastError().text());
    }
    store->configure();
    store->migrate(migrations);
    return store;
}

QSqlQuery &Store::statement(const QString &sql)
{
    const std::string key = sql.toStdString();
    auto it = statements_.find(key);
    if (it == statements_.end()) {
        auto query = std::make_unique<QSqlQuery>(QSqlDatabase::database(connectionName_, false));
        query->setForwardOnly(true);
        if (!query->prepare(sql))
            throw sqlError(query->lastError(), sql);
        it = statements_.emplace(key, std::move(query)).first;
    }
    return *it->second;
}

qint64 Store::run(const QString &sql, const QVariantList &values, const RowHandler &row)
{
    QSqlQuery &query = statement(sql);
    for (qsizetype i = 0; i < values.size(); ++i)
        query.bindValue(int(i), values[i]);
    if (!query.exec()) {
        const Error error = sqlError(query.lastError(), sql);
        query.finish();
        throw error;
    }
    qint64 result = 0;
    if (row) {
        try {
            while (query.next()) {
                row(query);
                ++result;
            }
        } catch (...) {
            query.finish();
            throw;
        }
        // `next` también dice que no hay más cuando no ha podido leerlo.
        if (query.lastError().isValid()) {
            const Error error = sqlError(query.lastError(), sql);
            query.finish();
            throw error;
        }
    } else {
        result = query.lastInsertId().toLongLong();
    }
    query.finish(); // suelta el candado de lectura
    return result;
}

QVariant Store::scalar(const QString &sql, const QVariantList &values)
{
    QVariant result;
    run(sql, values, [&](QSqlQuery &q) {
        if (!result.isValid())
            result = q.value(0);
    });
    return result;
}

int Store::schemaVersion() { return scalar(QStringLiteral("PRAGMA user_version")).toInt(); }

void Store::configure()
{
    static const QVersionNumber minimum(3, 37); // las tablas STRICT
    const QString version = scalar(QStringLiteral("SELECT sqlite_version()")).toString();
    if (QVersionNumber::fromString(version) < minimum)
        throw Error(QCoreApplication::translate("Store", "La instalación del programa no está completa."), QStringLiteral("SQLite %1").arg(version));

    run(QStringLiteral("PRAGMA foreign_keys = ON"));
    run(QStringLiteral("PRAGMA busy_timeout = 10000"));
    // Pasar a WAL necesita el fichero en exclusiva y no respeta busy_timeout: si otro lo está
    // abriendo en este momento, se vuelve a intentar.
    QString mode;
    for (int attempt = 0;; ++attempt) {
        try {
            mode = scalar(QStringLiteral("PRAGMA journal_mode = WAL")).toString();
            break;
        } catch (const Error &e) {
            if (attempt >= 100 || e.kind() != Error::Kind::Busy)
                throw;
            QThread::msleep(20);
        }
    }
    if (mode != QLatin1String("wal"))
        throw Error(QCoreApplication::translate("Store", "El catálogo está en una carpeta que no admite bases de datos."), mode);
    // En modo WAL, NORMAL basta para que un cierre inesperado no estropee el catálogo
    // (NF-8); lo más que se pierde es la última tanda, que se vuelve a escanear.
    run(QStringLiteral("PRAGMA synchronous = NORMAL"));
    // En KB, y por cada conexión: la ventana tiene tres. Con más no se gana tiempo, medido con cien mil
    // libros, y cada una se queda con lo suyo mientras el programa esté abierto (NF-6).
    run(QStringLiteral("PRAGMA cache_size = -8192"));
    run(QStringLiteral("PRAGMA temp_store = MEMORY"));
}

int Store::checkCatalog(int target)
{
    // Todo en una consulta: si otro está creando el catálogo, leerlo en varias mezclaría el
    // antes y el después.
    int current = 0;
    int id = 0;
    int objects = 0;
    run(QStringLiteral("SELECT (SELECT user_version FROM pragma_user_version), "
                       "(SELECT application_id FROM pragma_application_id), (SELECT count(*) FROM sqlite_schema)"),
        {}, [&](QSqlQuery &q) {
            current = q.value(0).toInt();
            id = q.value(1).toInt();
            objects = q.value(2).toInt();
        });
    if (id != catalogApplicationId && (id != 0 || objects > 0))
        throw Error(QCoreApplication::translate("Store", "El fichero no es un catálogo de Libros."), path_);
    if (current > target)
        throw Error(QCoreApplication::translate("Store", "El catálogo es de una versión más moderna del programa. Actualiza el programa para abrirlo."),
            path_, Error::Kind::Newer);
    return current;
}

void Store::migrate(const QList<Migration> &migrations)
{
    const int target = migrations.isEmpty() ? 0 : migrations.last().version;
    const int current = checkCatalog(target);
    if (current == target)
        return;

    if (current > 0)
        backupTo(QStringLiteral("%1.copia-v%2").arg(path_).arg(current));

    for (const Migration &migration : migrations) {
        if (migration.version <= current)
            continue;
        Transaction transaction(*this);
        for (const QString &sql : migration.statements)
            run(sql);
        // Hasta la versión 2, los libros de un mismo autor podían quedar ordenados por nombres distintos.
        if (migration.version == 3 && current > 0)
            refreshAuthorSorts();
        // Hasta la 6, el orden por título podía quedarse con el artículo de otro idioma.
        if (migration.version == 7 && current > 0)
            refreshTitleSorts();
        // Los PRAGMA no admiten parámetros; los números son del programa.
        run(QStringLiteral("PRAGMA application_id = %1").arg(catalogApplicationId));
        run(QStringLiteral("PRAGMA user_version = %1").arg(migration.version));
        transaction.commit();
    }
    statements_.clear(); // las sentencias preparadas antes no conocen el esquema nuevo
}

void Store::backupTo(const QString &destination)
{
    // Primero con otro nombre: la copia solo aparece cuando está completa, y si algo falla la
    // anterior sigue ahí.
    const QString partial = destination + QStringLiteral(".parcial");
    // Si no cabe, lo escrito no se queda ocupando el sitio que falta.
    const auto clean = qScopeGuard([&] {
        QFile::remove(partial);
        QFile::remove(partial + QStringLiteral("-journal"));
    });
    QFile::remove(partial);
    run(QStringLiteral("VACUUM INTO ?"), { text(partial) });
    QFile written(partial);
    const bool safe = written.open(QIODevice::ReadWrite) && syncFile(written);
    written.close();
    QFile::remove(destination);
    if (!safe || !QFile::rename(partial, destination))
        throw Error(QCoreApplication::translate("Store", "No se ha podido guardar la copia de seguridad del catálogo."), destination);
}

QStringList Store::integrityProblems()
{
    QStringList problems;
    run(QStringLiteral("PRAGMA integrity_check"), {}, [&](QSqlQuery &q) {
        const QString line = q.value(0).toString();
        if (line != QLatin1String("ok"))
            problems << line;
    });
    run(QStringLiteral("PRAGMA foreign_key_check"), {}, [&](QSqlQuery &q) {
        problems << QStringLiteral("referencia rota en %1, fila %2").arg(q.value(0).toString(), q.value(1).toString());
    });
    return problems;
}

Store::Transaction::Transaction(Store &store)
    : store_(store)
{
    // IMMEDIATE: coge el turno de escritura al empezar, en vez de fallar a mitad.
    store_.run(QStringLiteral("BEGIN IMMEDIATE"));
    store_.inTransaction_ = true;
}

Store::Transaction::~Transaction()
{
    if (!open_)
        return;
    store_.inTransaction_ = false;
    ++store_.rollbacks_;
    try {
        store_.run(QStringLiteral("ROLLBACK"));
    } catch (const Error &) {
        // No se puede hacer más: SQLite deshace la transacción al cerrar el catálogo.
    }
}

void Store::Transaction::commit()
{
    store_.run(QStringLiteral("COMMIT"));
    open_ = false;
    store_.inTransaction_ = false;
}

Store::Snapshot::Snapshot(Store &store)
    : store_(store)
    , own_(!store.inTransaction_)
{
    if (!own_)
        return;
    store_.run(QStringLiteral("BEGIN"));
    store_.inTransaction_ = true;
}

Store::Snapshot::~Snapshot()
{
    if (!own_)
        return;
    store_.inTransaction_ = false;
    try {
        store_.run(QStringLiteral("COMMIT"));
    } catch (const Error &) {
        // Solo se leía: no hay nada que perder.
    }
}

// --- Altas y bajas de colecciones ---------------------------------------------------------------------

void Store::checkRoot(const QString &root, qint64 exceptId)
{
    const QString key = rootKey(root);
    // Por donde lo llama el usuario, y donde está de verdad, si por el camino hay enlaces.
    const QFileInfo real(realCatalogPath(path_));
    const QString resolved = real.dir().canonicalPath() + QLatin1Char('/') + real.fileName();
    if (pathKey(QFileInfo(path_).absoluteFilePath()).startsWith(key) || pathKey(resolved).startsWith(key))
        throw Error(QCoreApplication::translate("Store", "Esa carpeta contiene los datos del programa y no puede ser una colección."), root);
    const QList<Collection> all = collections();
    for (const Collection &other : all) {
        if (other.id == exceptId)
            continue;
        const QString otherKey = rootKey(other.root);
        if (key == otherKey)
            throw Error(QCoreApplication::translate("Store", "Esa carpeta ya es la colección «%1».").arg(other.name), root);
        if (key.startsWith(otherKey))
            throw Error(QCoreApplication::translate("Store", "Esa carpeta ya está dentro de la colección «%1».").arg(other.name), root);
        if (otherKey.startsWith(key))
            throw Error(QCoreApplication::translate("Store", "Esa carpeta contiene la colección «%1».").arg(other.name), root);
    }
}

Collection Store::addCollection(const QString &name, const QString &root)
{
    const QFileInfo info(root);
    const QString canonical = info.canonicalFilePath();
    if (canonical.isEmpty() || !info.isDir())
        throw Error(QCoreApplication::translate("Store", "No se encuentra la carpeta."), root);
    checkRoot(canonical, 0);

    // El nombre se inventa a partir de la carpeta; si ya hay uno igual, se numera.
    const QString base = name.trimmed().isEmpty() ? QDir(canonical).dirName() : name.trimmed();
    QString unique = base.isEmpty() ? QCoreApplication::translate("Store", "Libros") : base;
    const QString stem = unique;
    for (int i = 2; scalar(QStringLiteral("SELECT 1 FROM coleccion WHERE nombre_clave = ?"), { pathKey(unique) })
                        .isValid();
         ++i) {
        unique = QStringLiteral("%1 (%2)").arg(stem).arg(i);
    }

    const qint64 id = run(QStringLiteral("INSERT INTO coleccion (nombre, nombre_clave, raiz, raiz_clave, creada) "
                                         "VALUES (?, ?, ?, ?, ?)"),
        { unique, pathKey(unique), canonical, rootKey(canonical), now() });
    return *collection(id);
}

QList<Collection> Store::collections()
{
    QList<Collection> list;
    run(QStringLiteral("SELECT id, nombre, raiz, disponible, texto_completo, coalesce(ultimo_escaneo, ''), de_convertidos "
                       "FROM coleccion ORDER BY nombre_clave"),
        {}, [&](QSqlQuery &q) {
            list.append({ q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toString(),
                q.value(3).toBool(), q.value(4).toBool(), q.value(5).toString(), q.value(6).toBool() });
        });
    return list;
}

Collection Store::convertedCollection(const QString &root)
{
    const QString canonical = QFileInfo(root).canonicalFilePath();
    const QList<Collection> all = collections();
    for (const Collection &c : all) {
        if (c.converted && !canonical.isEmpty() && rootKey(c.root) == rootKey(canonical))
            return c;
    }
    Transaction transaction(*this);
    const qint64 id = addCollection({}, root).id;
    run(QStringLiteral("UPDATE coleccion SET de_convertidos = 1 WHERE id = ?"), { id });
    transaction.commit();
    return *collection(id);
}

bool Store::isFreeRoot(const QString &real)
{
    try {
        checkRoot(real, 0);
        return true;
    } catch (const Error &) {
        return false;
    }
}

std::optional<Collection> Store::collection(qint64 id)
{
    const QList<Collection> all = collections();
    for (const Collection &c : all) {
        if (c.id == id)
            return c;
    }
    return std::nullopt;
}

void Store::setCollectionRoot(qint64 id, const QString &root)
{
    const QFileInfo info(root);
    const QString canonical = info.canonicalFilePath();
    if (canonical.isEmpty() || !info.isDir())
        throw Error(QCoreApplication::translate("Store", "No se encuentra la carpeta."), root);
    checkRoot(canonical, id);
    // La de los convertidos lo sigue siendo si se ha movido con su nombre. Si no, puede ser una con libros del usuario,
    // y ahí no se guarda nada (E-11).
    const std::optional<Collection> before = collection(id);
    const bool converted = before && before->converted
        && pathKey(QFileInfo(before->root).fileName()) == pathKey(QFileInfo(canonical).fileName());
    Transaction transaction(*this);
    run(QStringLiteral("UPDATE coleccion SET raiz = ?, raiz_clave = ?, de_convertidos = ? WHERE id = ?"),
        { canonical, rootKey(canonical), converted ? 1 : 0, id });
    if (converted)
        run(QStringLiteral("UPDATE OR REPLACE convertido SET carpeta = ? WHERE carpeta = ?"),
            { rootKey(canonical), rootKey(before->root) });
    transaction.commit();
}

void Store::setCollectionAvailable(qint64 id, bool available)
{
    run(QStringLiteral("UPDATE coleccion SET disponible = ? WHERE id = ?"), { available ? 1 : 0, id });
}

void Store::markCollectionScanned(qint64 id, const QDateTime &when)
{
    run(QStringLiteral("UPDATE coleccion SET ultimo_escaneo = ? WHERE id = ?"),
        { when.toUTC().toString(Qt::ISODate), id });
}

void Store::removeCollection(qint64 id)
{
    // Con un escaneo en marcha en otro programa, los números de lo que se borra acabarían en otros libros.
    QLockFile lock(scanLockPath());
    if (!acquireLock(lock, 3000) && lock.error() == QLockFile::LockFailedError)
        throw Error(QCoreApplication::translate("Store", "El programa está ocupado con los libros. Inténtalo dentro de un momento."),
            lock.fileName(), Error::Kind::Busy);
    Transaction transaction(*this);
    // Las que tienen libros aquí y en otra colección.
    QList<qint64> shared;
    run(QStringLiteral("SELECT DISTINCT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE f.coleccion = ? "
                       "AND EXISTS (SELECT 1 FROM edicion e2 JOIN fichero f2 ON f2.edicion = e2.id "
                       "WHERE e2.obra = e.obra AND f2.coleccion <> f.coleccion)"),
        { id }, [&](QSqlQuery &q) { shared << q.value(0).toLongLong(); });
    // Primero se sueltan los ficheros, y luego lo que se queda sin ninguno: una obra con
    // ficheros en otra colección se conserva.
    run(QStringLiteral("DELETE FROM coleccion WHERE id = ?"), { id });
    run(QStringLiteral("DELETE FROM edicion WHERE NOT EXISTS (SELECT 1 FROM fichero f WHERE f.edicion = edicion.id)"));
    for (const qint64 work : std::as_const(shared))
        afterLosingEditions(work);
    removeOrphans();
    // Lo que se podía deshacer habla de libros que ya no están.
    clearHistory();
    transaction.commit();
}

// Una obra que agrupaba libros de varias colecciones, y se ha quitado una.
void Store::afterLosingEditions(qint64 workId)
{
    QList<std::pair<qint64, QVariant>> editions;
    run(QStringLiteral("SELECT id, obra_previa FROM edicion WHERE obra = ? ORDER BY id"), { workId },
        [&](QSqlQuery &q) { editions.append({ q.value(0).toLongLong(), q.value(1) }); });
    if (editions.isEmpty())
        return;
    // Si solo queda uno, y venía de otra obra, vuelve a ella, con las correcciones que tuviera: los
    // datos de esta eran de un libro que ya no está.
    const QVariant previous = editions.first().second;
    if (editions.size() == 1 && !previous.isNull() && previous.toLongLong() != workId && !isLive(previous.toLongLong())) {
        run(QStringLiteral("UPDATE edicion SET obra = ?, obra_previa = NULL WHERE id = ?"),
            { previous, editions.first().first });
        updateSorts(previous.toLongLong());
        indexWork(previous.toLongLong());
        refreshFromSources(previous.toLongLong(), workFields());
        return;
    }
    updateSorts(workId);
    indexWork(workId);
    refreshFromSources(workId, workFields());
}

void Store::refreshAuthorSorts()
{
    QList<std::pair<qint64, QString>> sorts;
    run(QStringLiteral("SELECT o.id, coalesce((SELECT a.nombre_orden FROM obra_autor oa JOIN autor a ON a.id = oa.autor "
                       "WHERE oa.obra = o.id AND oa.papel = 'autor' ORDER BY oa.orden LIMIT 1), ''), o.autor_orden FROM obra o"),
        {}, [&](QSqlQuery &q) {
            const QString sort = fold(q.value(1).toString());
            if (sort != q.value(2).toString())
                sorts.append({ q.value(0).toLongLong(), sort });
        });
    for (const auto &[work, sort] : std::as_const(sorts))
        run(QStringLiteral("UPDATE obra SET autor_orden = ? WHERE id = ?"), { text(sort), work });
}

void Store::refreshTitleSorts()
{
    QList<std::pair<qint64, QString>> sorts;
    run(QStringLiteral("SELECT o.id, o.titulo, o.titulo_orden, (SELECT e.idioma FROM edicion e JOIN fichero f ON f.edicion = e.id "
                       "JOIN obra p ON p.id = e.obra WHERE e.obra = o.id ORDER BY (f.id IS p.principal) DESC, f.id LIMIT 1) "
                       "FROM obra o WHERE o.visible = 1"),
        {}, [&](QSqlQuery &q) {
            const QString sort = titleSortKey(q.value(1).toString(), q.value(3).toString());
            if (sort != q.value(2).toString())
                sorts.append({ q.value(0).toLongLong(), sort });
        });
    for (const auto &[work, sort] : std::as_const(sorts))
        run(QStringLiteral("UPDATE obra SET titulo_orden = ? WHERE id = ?"), { text(sort), work });
}

void Store::removeOrphans()
{
    run(QStringLiteral("DELETE FROM edicion WHERE NOT EXISTS (SELECT 1 FROM fichero f WHERE f.edicion = edicion.id)"));
    // Una obra vacía se conserva si de ella salió una edición que está en otra: ver `splitWork`.
    run(QStringLiteral("DELETE FROM obra WHERE NOT EXISTS (SELECT 1 FROM edicion e WHERE e.obra = obra.id) "
                       "AND NOT EXISTS (SELECT 1 FROM edicion e WHERE e.obra_previa = obra.id)"));
    run(QStringLiteral("DELETE FROM serie WHERE NOT EXISTS (SELECT 1 FROM obra o WHERE o.serie = serie.id)"));
    run(QStringLiteral("DELETE FROM etiqueta WHERE NOT EXISTS "
                       "(SELECT 1 FROM obra_etiqueta oe WHERE oe.etiqueta = etiqueta.id)"));
    // Un autor con alias añadidos es fruto de una fusión del usuario y se conserva (M-5).
    run(QStringLiteral("DELETE FROM autor WHERE NOT EXISTS (SELECT 1 FROM obra_autor oa WHERE oa.autor = autor.id) "
                       "AND (SELECT count(*) FROM autor_alias a WHERE a.autor = autor.id) <= 1"));
}

// --- Ficheros --------------------------------------------------------------------------

KnownFile Store::knownFileFrom(QSqlQuery &q)
{
    KnownFile f;
    f.id = q.value(0).toLongLong();
    f.collectionId = q.value(1).toLongLong();
    f.path = q.value(2).toString();
    f.pathKey = q.value(3).toString();
    f.format = q.value(4).toString();
    f.size = q.value(5).toLongLong();
    f.mtimeMs = q.value(6).toLongLong();
    if (!q.value(7).isNull())
        f.quickHash = static_cast<quint64>(q.value(7).toLongLong());
    f.state = q.value(8).toString();
    f.accessible = q.value(9).toBool();
    f.retry = q.value(10).toBool();
    f.readerVersion = q.value(11).toInt();
    f.externalSignature = static_cast<quint64>(q.value(12).toLongLong());
    f.incomplete = q.value(13).toBool();
    return f;
}

namespace {
const QString fileColumns = QStringLiteral("f.id, f.coleccion, f.ruta, f.ruta_clave, f.formato, f.tamano, "
                                           "f.modificado, f.huella_rapida, f.estado, f.accesible, f.reintentar, "
                                           "f.version_lector, f.firma_externa, "
                                           "(SELECT o.datos_incompletos FROM edicion e JOIN obra o ON o.id = e.obra WHERE e.id = f.edicion)");
} // namespace

QList<KnownFile> Store::knownFiles(qint64 collectionId)
{
    QList<KnownFile> list;
    run(QStringLiteral("SELECT %1 FROM fichero f WHERE f.coleccion = ?").arg(fileColumns), { collectionId },
        [&](QSqlQuery &q) { list.append(knownFileFrom(q)); });
    return list;
}

QList<KnownFile> Store::filesByQuickHash(quint64 quickHash, qint64 size, qint64 notInCollection)
{
    QList<KnownFile> list;
    run(QStringLiteral("SELECT %1 FROM fichero f WHERE f.huella_rapida = ? AND f.tamano = ? AND f.coleccion <> ? "
                       "ORDER BY f.id")
            .arg(fileColumns),
        { static_cast<qint64>(quickHash), size, notInCollection },
        [&](QSqlQuery &q) { list.append(knownFileFrom(q)); });
    return list;
}

std::optional<KnownFile> Store::fileAt(const QString &path)
{
    const QString key = pathKey(path);
    const QList<Collection> all = collections();
    for (const Collection &c : all) {
        const QString root = rootKey(c.root);
        if (!key.startsWith(root))
            continue;
        const QVariant id = scalar(
            QStringLiteral("SELECT id FROM fichero WHERE coleccion = ? AND ruta_clave = ? AND estado <> 'desaparecido'"),
            { c.id, key.mid(root.size()) });
        return id.isValid() ? knownFile(id.toLongLong()) : std::nullopt;
    }
    return std::nullopt;
}

bool Store::isCatalogued(const QString &file) { return fileAt(file).has_value(); }

bool Store::hasFiles(qint64 collectionId)
{
    return scalar(QStringLiteral("SELECT 1 FROM fichero WHERE coleccion = ? AND estado <> 'desaparecido' LIMIT 1"),
        { collectionId }).isValid();
}

qint64 Store::workAt(const QString &path)
{
    const QString key = pathKey(path);
    const QList<Collection> all = collections();
    for (const Collection &c : all) {
        const QString root = rootKey(c.root);
        if (key.startsWith(root))
            return scalar(QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion "
                                         "WHERE f.coleccion = ? AND f.ruta_clave = ?"),
                { c.id, key.mid(root.size()) }).toLongLong();
    }
    return 0;
}

void Store::addConversion(const QString &file, const QString &source)
{
    const std::optional<KnownFile> original = fileAt(source);
    if (!original || !original->quickHash)
        return;
    const QFileInfo info(file);
    run(QStringLiteral("INSERT OR REPLACE INTO convertido (carpeta, nombre_clave, huella_rapida, tamano) VALUES (?, ?, ?, ?)"),
        { rootKey(info.path()), pathKey(info.fileName()), static_cast<qint64>(*original->quickHash), original->size });
}

QStringList Store::conversions(const QString &folder, qint64 workId)
{
    QStringList names;
    const auto add = [&](QSqlQuery &q) { names << q.value(0).toString(); };
    if (workId == 0)
        run(QStringLiteral("SELECT nombre_clave FROM convertido WHERE carpeta = ?"), { rootKey(folder) }, add);
    else
        run(QStringLiteral("SELECT DISTINCT c.nombre_clave FROM edicion e CROSS JOIN fichero f ON f.edicion = e.id "
                           "CROSS JOIN convertido c ON c.huella_rapida = f.huella_rapida AND c.tamano = f.tamano "
                           "WHERE e.obra = ? AND c.carpeta = ? ORDER BY c.nombre_clave"),
            { workId, rootKey(folder) }, add);
    return names;
}

std::optional<KnownFile> Store::knownFile(qint64 fileId)
{
    std::optional<KnownFile> found;
    run(QStringLiteral("SELECT %1 FROM fichero f WHERE f.id = ?").arg(fileColumns), { fileId },
        [&](QSqlQuery &q) { found = knownFileFrom(q); });
    return found;
}

QString Store::scanLockPath() const { return realCatalogPath(path_) + QStringLiteral(".escaneo"); }

bool Store::discardUntouched(qint64 fileId)
{
    const QVariant work = scalar(
        QStringLiteral("SELECT o.id FROM fichero f JOIN edicion e ON e.id = f.edicion JOIN obra o ON o.id = e.obra "
                       "WHERE f.id = ? AND o.principal IS NULL AND e.obra_previa IS NULL "
                       "AND NOT EXISTS (SELECT 1 FROM correccion c WHERE c.obra = o.id OR c.edicion = e.id) "
                       "AND (SELECT count(*) FROM edicion e2 WHERE e2.obra = o.id OR e2.obra_previa = o.id) = 1 "
                       "AND (SELECT count(*) FROM fichero f2 WHERE f2.edicion = e.id) = 1 "
                       "AND NOT EXISTS (SELECT 1 FROM distinto d WHERE o.id IN (d.menor, d.mayor))"),
        { fileId });
    if (!work.isValid())
        return false;
    run(QStringLiteral("DELETE FROM fichero WHERE id = ?"), { fileId });
    run(QStringLiteral("DELETE FROM edicion WHERE obra = ?"), { work });
    // Si hay algo que deshacer o rehacer, el número no puede pasar a otro libro: se queda la obra, vacía y
    // sin verse.
    if (lastChange() || lastUndone())
        indexWork(work.toLongLong());
    else
        run(QStringLiteral("DELETE FROM obra WHERE id = ?"), { work });
    return true;
}

qint64 Store::authorId(const AuthorName &name)
{
    const QVariant id = scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), { name.key });
    if (id.isValid())
        return id.toLongLong();
    const qint64 created = run(QStringLiteral("INSERT INTO autor (nombre, nombre_orden) VALUES (?, ?)"),
        { name.display, name.sort });
    run(QStringLiteral("INSERT INTO autor_alias (clave, autor) VALUES (?, ?)"), { name.key, created });
    return created;
}

qint64 Store::seriesId(const QString &name)
{
    QString key = fold(name);
    if (key.isEmpty())
        key = pathKey(name);
    const QVariant id = scalar(QStringLiteral("SELECT id FROM serie WHERE clave = ?"), { key });
    return id.isValid() ? id.toLongLong()
                        : run(QStringLiteral("INSERT INTO serie (nombre, clave) VALUES (?, ?)"), { name, key });
}

qint64 Store::tagId(const QString &name)
{
    QString key = fold(name);
    if (key.isEmpty())
        key = pathKey(name);
    const QVariant id = scalar(QStringLiteral("SELECT id FROM etiqueta WHERE clave = ?"), { key });
    return id.isValid() ? id.toLongLong()
                        : run(QStringLiteral("INSERT INTO etiqueta (nombre, clave) VALUES (?, ?)"), { name, key });
}

bool Store::isCorrected(const QString &column, qint64 id, const QString &field)
{
    return scalar(QStringLiteral("SELECT 1 FROM correccion WHERE %1 = ? AND campo = ?").arg(column), { id, field })
        .isValid();
}

void Store::setPeople(qint64 workId, const ResolvedBook &book)
{
    run(QStringLiteral("DELETE FROM obra_autor WHERE obra = ?"), { workId });
    int order = 0;
    for (const auto &[name, role] : book.people) {
        const qint64 author = authorId(name);
        run(QStringLiteral("INSERT OR IGNORE INTO obra_autor (obra, papel, autor, orden) VALUES (?, ?, ?, ?)"),
            { workId, roleCode(role), author, order++ });
    }
    // Por el nombre del autor y no por el que dice este fichero: si no, los libros de uno mismo se separan.
    updateAuthorSort(workId);
}

void Store::setFileTags(qint64 workId, const QStringList &tags)
{
    run(QStringLiteral("DELETE FROM obra_etiqueta WHERE obra = ? AND origen = 'fichero'"), { workId });
    for (const QString &tag : tags) {
        run(QStringLiteral("INSERT OR IGNORE INTO obra_etiqueta (obra, etiqueta, origen) VALUES (?, ?, 'fichero')"),
            { workId, tagId(tag) });
    }
}

void Store::storeExtracted(qint64 fileId, const ResolvedBook &book)
{
    run(QStringLiteral("DELETE FROM metadato_extraido WHERE fichero = ?"), { fileId });
    storeExtracted(fileId, QStringLiteral("fichero"), book.extracted);
    if (book.external)
        storeExtracted(fileId, book.externalSource, *book.external);
}

void Store::storeExtracted(qint64 fileId, const QString &source, const BookMetadata &m)
{
    const auto put = [&](const QString &field, int order, const QString &value) {
        if (!value.isEmpty()) {
            run(QStringLiteral("INSERT INTO metadato_extraido (fichero, fuente, campo, orden, valor) "
                               "VALUES (?, ?, ?, ?, ?)"),
                { fileId, source, field, order, value });
        }
    };
    put(QStringLiteral("titulo"), 0, m.title);
    int order = 0;
    for (const Contributor &c : m.contributors)
        put(roleCode(c.role), order++, c.name);
    put(QStringLiteral("serie"), 0, m.series);
    if (m.seriesIndex)
        put(QStringLiteral("posicion_serie"), 0, plainNumber(*m.seriesIndex));
    put(QStringLiteral("idioma"), 0, m.language);
    put(QStringLiteral("isbn"), 0, m.isbn);
    put(QStringLiteral("editorial"), 0, m.publisher);
    put(QStringLiteral("fecha"), 0, m.date);
    put(QStringLiteral("descripcion"), 0, m.description);
    order = 0;
    for (const QString &tag : m.tags)
        put(QStringLiteral("etiqueta"), order++, tag);
    order = 0;
    for (const QString &name : m.contents)
        put(QStringLiteral("contenido"), order++, name);
    if (m.rating)
        put(QStringLiteral("valoracion"), 0, QString::number(*m.rating));
    if (m.weak)
        put(QStringLiteral("indicio"), 0, QStringLiteral("1"));
}

qint64 Store::insertBook(qint64 collectionId, const FileData &file, const ResolvedBook &book)
{
    const BookMetadata &m = book.current;
    const QVariant series = book.series.isEmpty() ? QVariant() : QVariant(seriesId(book.series));
    const QVariant seriesSort = book.series.isEmpty() ? QVariant() : QVariant(fold(book.series));
    const QString added = now();
    const qint64 workId = run(
        QStringLiteral("INSERT INTO obra (titulo, titulo_orden, descripcion, serie, serie_orden, posicion_serie, "
                       "fecha_orden, datos_incompletos, incorporada) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)"),
        { book.title, text(titleSortKey(book.title, m.language)), text(m.description), series, seriesSort,
            number(book.seriesIndex), text(m.date), book.incomplete() ? 1 : 0, added });
    const qint64 editionId
        = run(QStringLiteral("INSERT INTO edicion (obra, idioma, editorial, fecha, isbn) VALUES (?, ?, ?, ?, ?)"),
            { workId, text(m.language), text(m.publisher), text(m.date), text(m.isbn) });
    const qint64 fileId = run(
        QStringLiteral("INSERT INTO fichero (coleccion, ruta, ruta_clave, formato, tamano, modificado, "
                       "huella_rapida, edicion, estado, reintentar, version_lector, firma_externa, portada) "
                       "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"),
        { collectionId, file.path, pathKey(file.path), file.format, file.size, file.mtimeMs, integer(file.quickHash),
            editionId, file.unreadable ? QStringLiteral("ilegible") : QStringLiteral("presente"), file.retry ? 1 : 0,
            file.readerVersion, static_cast<qint64>(file.externalSignature), text(m.coverPath) });
    setPeople(workId, book);
    setFileTags(workId, m.tags);
    storeExtracted(fileId, book);
    indexWork(workId);
    return fileId;
}

void Store::updateBook(qint64 fileId, const FileData &file, const ResolvedBook &book)
{
    const BookMetadata &m = book.current;
    // Si el contenido ha cambiado, la huella completa que hubiera ya no vale.
    run(QStringLiteral("UPDATE fichero SET ruta = ?, ruta_clave = ?, formato = ?, tamano = ?, modificado = ?, "
                       "huella_completa = CASE WHEN huella_rapida IS ? AND tamano = ? THEN huella_completa END, "
                       "huella_rapida = ?, estado = 'presente', accesible = 1, desaparecido_desde = NULL, "
                       "reintentar = ?, version_lector = ?, firma_externa = ?, portada = ? WHERE id = ?"),
        { file.path, pathKey(file.path), file.format, file.size, file.mtimeMs, integer(file.quickHash), file.size,
            integer(file.quickHash), file.retry ? 1 : 0, file.readerVersion,
            static_cast<qint64>(file.externalSignature), text(m.coverPath), fileId });
    storeExtracted(fileId, book);

    qint64 workId = 0;
    qint64 editionId = 0;
    run(QStringLiteral("SELECT e.obra, e.id FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE f.id = ?"),
        { fileId }, [&](QSqlQuery &q) {
            workId = q.value(0).toLongLong();
            editionId = q.value(1).toLongLong();
        });
    // Los datos de la edición salen de su primer fichero; los de la obra, del principal.
    const qint64 firstOfEdition
        = scalar(QStringLiteral("SELECT min(id) FROM fichero WHERE edicion = ?"), { editionId }).toLongLong();
    if (firstOfEdition == fileId) {
        const std::pair<const char *, const QString &> fields[] {
            { "idioma", m.language },
            { "editorial", m.publisher },
            { "fecha", m.date },
            { "isbn", m.isbn },
        };
        for (const auto &[field, value] : fields) {
            const QString name = QString::fromLatin1(field);
            if (!isCorrected(QStringLiteral("edicion"), editionId, name))
                run(QStringLiteral("UPDATE edicion SET %1 = ? WHERE id = ?").arg(name), { text(value), editionId });
        }
    }
    if (primaryFile(workId) != fileId) {
        updateSorts(workId);
        indexWork(workId);
        return;
    }

    // Un campo corregido por el usuario no se toca (M-3).
    if (!isCorrected(QStringLiteral("obra"), workId, QStringLiteral("titulo")))
        run(QStringLiteral("UPDATE obra SET titulo = ? WHERE id = ?"), { book.title, workId });
    if (!isCorrected(QStringLiteral("obra"), workId, QStringLiteral("descripcion")))
        run(QStringLiteral("UPDATE obra SET descripcion = ? WHERE id = ?"), { text(m.description), workId });
    if (!isCorrected(QStringLiteral("obra"), workId, QStringLiteral("serie"))) {
        const bool none = book.series.isEmpty();
        run(QStringLiteral("UPDATE obra SET serie = ?, serie_orden = ?, posicion_serie = ? WHERE id = ?"),
            { none ? QVariant() : QVariant(seriesId(book.series)), none ? QVariant() : QVariant(fold(book.series)),
                number(book.seriesIndex), workId });
    }
    if (!isCorrected(QStringLiteral("obra"), workId, QStringLiteral("autores")))
        setPeople(workId, book);
    if (!isCorrected(QStringLiteral("obra"), workId, QStringLiteral("etiquetas")))
        setFileTags(workId, m.tags);
    const bool incomplete
        = (book.missingTitle && !isCorrected(QStringLiteral("obra"), workId, QStringLiteral("titulo")))
        || (book.missingAuthor && !isCorrected(QStringLiteral("obra"), workId, QStringLiteral("autores")));
    updateIncomplete(workId, incomplete);
    indexWork(workId);
    updateSorts(workId);
}

void Store::relocateFile(qint64 fileId, qint64 collectionId, const QString &path, qint64 mtimeMs)
{
    // Con otra fecha el contenido puede haber cambiado por el centro, donde no mira la huella rápida.
    run(QStringLiteral("UPDATE fichero SET coleccion = ?, ruta = ?, ruta_clave = ?, "
                       "huella_completa = CASE WHEN modificado = ? THEN huella_completa END, modificado = ?, "
                       "estado = CASE WHEN estado = 'desaparecido' THEN 'presente' ELSE estado END, "
                       "accesible = 1, desaparecido_desde = NULL WHERE id = ?"),
        { collectionId, path, pathKey(path), mtimeMs, mtimeMs, fileId });
    run(QStringLiteral("UPDATE incidencia SET coleccion = ?, ruta = ? WHERE fichero = ?"),
        { collectionId, path, fileId });
}

void Store::markUnreadable(qint64 fileId, const FileData &file)
{
    // Si no se sabe qué contiene, lo que se sabía (huella, tamaño y fecha) se conserva: es su identidad,
    // y al no encajar con el disco se volverá a mirar.
    if (!file.quickHash) {
        run(QStringLiteral("UPDATE fichero SET estado = 'ilegible', accesible = 1, desaparecido_desde = NULL, "
                           "reintentar = 1 WHERE id = ?"),
            { fileId });
        return;
    }
    run(QStringLiteral("UPDATE fichero SET tamano = ?, modificado = ?, formato = ?, "
                       "huella_completa = CASE WHEN huella_rapida IS ? AND tamano = ? THEN huella_completa END, "
                       "huella_rapida = ?, estado = 'ilegible', accesible = 1, "
                       "desaparecido_desde = NULL, reintentar = ?, version_lector = ?, firma_externa = ? "
                       "WHERE id = ?"),
        { file.size, file.mtimeMs, file.format, integer(file.quickHash), file.size, integer(file.quickHash),
            file.retry ? 1 : 0, file.readerVersion, static_cast<qint64>(file.externalSignature), fileId });
}

void Store::detachPath(qint64 fileId)
{
    // Una ruta no empieza por un carácter de control: esta clave no choca con ninguna.
    run(QStringLiteral("UPDATE fichero SET ruta_clave = char(1) || id WHERE id = ?"), { fileId });
}

void Store::markPresent(qint64 fileId)
{
    run(QStringLiteral("UPDATE fichero SET estado = CASE WHEN estado = 'desaparecido' THEN 'presente' ELSE estado END, "
                       "accesible = 1, desaparecido_desde = NULL WHERE id = ?"),
        { fileId });
}

void Store::markMissing(qint64 fileId)
{
    // Su incidencia se va con él, que si no se contaría para siempre; y si vuelve, se lee otra vez.
    run(QStringLiteral("UPDATE fichero SET accesible = 1, desaparecido_desde = ?, "
                       "reintentar = CASE WHEN estado = 'ilegible' OR EXISTS (SELECT 1 FROM incidencia i "
                       "WHERE i.fichero = fichero.id) THEN 1 ELSE reintentar END, estado = 'desaparecido' "
                       "WHERE id = ? AND estado <> 'desaparecido'"),
        { now(), fileId });
    run(QStringLiteral("DELETE FROM incidencia WHERE fichero = ?"), { fileId });
}

void Store::setAccessible(qint64 fileId, bool accessible)
{
    run(QStringLiteral("UPDATE fichero SET accesible = ? WHERE id = ?"), { accessible ? 1 : 0, fileId });
}

bool Store::isKnownAuthor(const QString &key)
{
    return scalar(QStringLiteral("SELECT 1 FROM autor_alias a JOIN obra_autor oa ON oa.autor = a.autor "
                                 "JOIN obra o ON o.id = oa.obra "
                                 "WHERE a.clave = ? AND o.datos_incompletos = 0 LIMIT 1"),
        { key })
        .isValid();
}

QList<KnownFile> Store::filesNeedingFullHash(qint64 collectionId)
{
    QList<KnownFile> list;
    run(QStringLiteral("SELECT %1 FROM fichero f WHERE f.huella_completa IS NULL AND f.estado <> 'desaparecido' "
                       "AND f.huella_rapida IS NOT NULL AND EXISTS (SELECT 1 FROM fichero g "
                       "WHERE g.huella_rapida = f.huella_rapida AND g.tamano = f.tamano AND g.id <> f.id "
                       "AND ? IN (f.coleccion, g.coleccion))")
            .arg(fileColumns),
        { collectionId }, [&](QSqlQuery &q) { list.append(knownFileFrom(q)); });
    return list;
}

void Store::setFullHash(qint64 fileId, quint64 hash)
{
    run(QStringLiteral("UPDATE fichero SET huella_completa = ? WHERE id = ?"),
        { static_cast<qint64>(hash), fileId });
}

// --- Incidencias -------------------------------------------------------------------------

void Store::clearFileIssues(qint64 fileId)
{
    run(QStringLiteral("DELETE FROM incidencia WHERE fichero = ?"), { fileId });
}

void Store::clearLooseIssues(qint64 collectionId)
{
    run(QStringLiteral("DELETE FROM incidencia WHERE coleccion = ? AND fichero IS NULL"), { collectionId });
}

void Store::addIssue(const Issue &issue)
{
    run(QStringLiteral("INSERT INTO incidencia (coleccion, fichero, ruta, tipo, detalle, fecha) "
                       "VALUES (?, ?, ?, ?, ?, ?)"),
        { issue.collectionId, issue.fileId ? QVariant(*issue.fileId) : QVariant(), text(issue.path),
            issueCode(issue.type), text(issue.details), now() });
}

QList<Issue> Store::issues(std::optional<qint64> collectionId)
{
    QList<Issue> list;
    run(QStringLiteral("SELECT i.coleccion, i.fichero, i.ruta, i.tipo, i.detalle, i.fecha, f.tamano, "
                       "f.firma_externa <> 0, f.estado <> 'desaparecido' AND f.accesible = 1 AND c.disponible = 1, "
                       "f.modificado, f.huella_rapida "
                       "FROM incidencia i CROSS JOIN coleccion c ON c.id = i.coleccion "
                       "LEFT JOIN fichero f ON f.id = i.fichero "
                       "WHERE i.coleccion = coalesce(?, i.coleccion) ORDER BY i.tipo, i.ruta"),
        { collectionId ? QVariant(*collectionId) : QVariant() }, [&](QSqlQuery &q) {
            Issue issue;
            issue.collectionId = q.value(0).toLongLong();
            if (!q.value(1).isNull())
                issue.fileId = q.value(1).toLongLong();
            issue.path = q.value(2).toString();
            issue.type = issueFromCode(q.value(3).toString()).value_or(IssueType::Corrupt);
            issue.details = q.value(4).toString();
            issue.date = q.value(5).toString();
            // De uno que se ha quedado vacío, el catálogo recuerda el tamaño de antes.
            issue.size = issue.type == IssueType::Empty ? 0 : q.value(6).toLongLong();
            issue.external = q.value(7).toBool();
            issue.removable = isBookFault(issue.type) && q.value(8).toBool();
            if (issue.fileId)
                issue.stamp = { q.value(6).toLongLong(), q.value(9).toLongLong(),
                    q.value(10).isNull() ? std::nullopt
                                         : std::optional(static_cast<quint64>(q.value(10).toLongLong())) };
            list.append(issue);
        });
    return list;
}

std::optional<IssueType> Store::fileIssue(qint64 fileId)
{
    return issueFromCode(
        scalar(QStringLiteral("SELECT tipo FROM incidencia WHERE fichero = ? LIMIT 1"), { fileId }).toString());
}

// --- Búsqueda y consulta -----------------------------------------------------------------

void Store::indexWork(qint64 workId)
{
    // Una obra sin ficheros, porque se ha agrupado en otra, no se busca.
    if (!isLive(workId)) {
        run(QStringLiteral("DELETE FROM indice_metadatos WHERE rowid = ?"), { workId });
        return;
    }
    QString title, series, publisher, isbn, contents;
    QStringList authors, tags;
    run(QStringLiteral("SELECT o.titulo, coalesce(s.nombre, '') FROM obra o LEFT JOIN serie s ON s.id = o.serie "
                       "WHERE o.id = ?"),
        { workId }, [&](QSqlQuery &q) {
            title = q.value(0).toString();
            series = q.value(1).toString();
        });
    run(QStringLiteral("SELECT editorial, isbn FROM edicion WHERE obra = ?"), { workId }, [&](QSqlQuery &q) {
        publisher += q.value(0).toString() + QLatin1Char(' ');
        isbn += q.value(1).toString() + QLatin1Char(' ');
    });
    // Además del nombre, sus alias: así «abc ferran» encuentra a «A. B. C. Ferrán».
    run(QStringLiteral("SELECT a.nombre || ' ' || coalesce((SELECT group_concat(x.clave, ' ') FROM autor_alias x "
                       "WHERE x.autor = a.id), '') FROM obra_autor oa JOIN autor a ON a.id = oa.autor "
                       "WHERE oa.obra = ?"),
        { workId }, [&](QSqlQuery &q) { authors << q.value(0).toString(); });
    run(QStringLiteral("SELECT e.nombre FROM obra_etiqueta oe JOIN etiqueta e ON e.id = oe.etiqueta "
                       "WHERE oe.obra = ?"),
        { workId }, [&](QSqlQuery &q) { tags << q.value(0).toString(); });
    // Si agrupa varios, que se encuentre también por el título de los otros.
    run(QStringLiteral("SELECT DISTINCT p.titulo FROM edicion e JOIN obra p ON p.id = e.obra_previa "
                       "WHERE e.obra = ?"),
        { workId }, [&](QSqlQuery &q) { contents += q.value(0).toString() + QLatin1Char(' '); });

    run(QStringLiteral("SELECT m.valor FROM edicion e JOIN fichero f ON f.edicion = e.id "
                       "JOIN metadato_extraido m ON m.fichero = f.id "
                       "WHERE e.obra = ? AND m.fuente = 'fichero' AND m.campo = 'contenido'"),
        { workId }, [&](QSqlQuery &q) { contents += q.value(0).toString() + QLatin1Char(' '); });

    run(QStringLiteral("DELETE FROM indice_metadatos WHERE rowid = ?"), { workId });
    run(QStringLiteral("INSERT INTO indice_metadatos (rowid, titulo, autores, serie, etiquetas, editorial, isbn, "
                       "contenido) VALUES (?, ?, ?, ?, ?, ?, ?, ?)"),
        { workId, fold(title), fold(authors.join(QLatin1Char(' '))), fold(series),
            fold(tags.join(QLatin1Char(' '))), fold(publisher), fold(isbn), fold(contents) });
}

namespace {
const QString locationColumns = QStringLiteral("f.id, c.raiz || '/' || f.ruta, f.formato, f.portada, "
                                               "f.huella_rapida, f.firma_externa, c.disponible AND f.accesible, "
                                               "c.nombre");
} // namespace

FileLocation Store::locationFrom(const QSqlQuery &q, int first)
{
    FileLocation l;
    l.fileId = q.value(first).toLongLong();
    l.path = q.value(first + 1).toString();
    l.format = q.value(first + 2).toString();
    l.coverPath = q.value(first + 3).toString();
    const auto external = static_cast<quint64>(q.value(first + 5).toLongLong());
    l.external = external != 0;
    if (!q.value(first + 4).isNull())
        l.coverKey = static_cast<quint64>(q.value(first + 4).toLongLong()) ^ (external * 0x9E3779B97F4A7C15ULL);
    // Y si el lector ha aprendido a encontrarla, ya no vale que se apuntara que no tenía.
    if (l.coverKey && !l.coverPath.isEmpty()) {
        const QByteArray path = l.coverPath.toUtf8();
        l.coverKey ^= xxh64(path.constData(), size_t(path.size()), 1);
    }
    l.available = q.value(first + 6).toBool();
    l.collection = q.value(first + 7).toString();
    return l;
}

std::optional<FileLocation> Store::fileLocation(qint64 fileId)
{
    std::optional<FileLocation> location;
    run(QStringLiteral("SELECT %1 FROM fichero f JOIN coleccion c ON c.id = f.coleccion WHERE f.id = ?")
            .arg(locationColumns),
        { fileId }, [&](QSqlQuery &q) { location = locationFrom(q, 0); });
    return location;
}

QList<WorkFile> Store::workFiles(qint64 workId)
{
    QList<WorkFile> files;
    run(QStringLiteral("SELECT c.raiz || '/' || f.ruta, f.formato, f.estado = 'presente' FROM fichero f "
                       "JOIN edicion e ON e.id = f.edicion JOIN coleccion c ON c.id = f.coleccion "
                       "WHERE e.obra = ? AND f.estado <> 'desaparecido' ORDER BY f.id"),
        { workId }, [&](QSqlQuery &q) {
            files.append({ q.value(0).toString(), q.value(1).toString(), q.value(2).toBool() });
        });
    return files;
}

QString Store::authorSort(qint64 workId)
{
    QStringList names;
    run(QStringLiteral("SELECT a.nombre_orden FROM obra_autor oa JOIN autor a ON a.id = oa.autor "
                       "WHERE oa.obra = ? AND oa.papel = 'autor' ORDER BY oa.orden"),
        { workId }, [&](QSqlQuery &q) { names << q.value(0).toString(); });
    return names.join(QStringLiteral(" & "));
}

QList<SearchRow> Store::rows(const QList<qint64> &workIds)
{
    QList<SearchRow> rows;
    rows.reserve(workIds.size());
    for (const qint64 id : workIds) {
        SearchRow row;
        qint64 principal = 0;
        run(QStringLiteral(
                "SELECT o.id, o.titulo, "
                "(SELECT group_concat(nombre, ' & ') FROM (SELECT a.nombre FROM obra_autor oa "
                "  JOIN autor a ON a.id = oa.autor WHERE oa.obra = o.id AND oa.papel = 'autor' ORDER BY oa.orden)), "
                "(SELECT s.nombre FROM serie s WHERE s.id = o.serie), o.posicion_serie, o.principal "
                "FROM obra o WHERE o.id = ?"),
            { id }, [&](QSqlQuery &q) {
                row.workId = q.value(0).toLongLong();
                row.title = q.value(1).toString();
                row.authors = q.value(2).toString();
                row.series = q.value(3).toString();
                if (!q.value(4).isNull())
                    row.seriesIndex = q.value(4).toDouble();
                principal = q.value(5).toLongLong();
            });
        if (!row.workId)
            continue; // se ha quitado entre la búsqueda y ahora
        QStringList formats;
        run(QStringLiteral("SELECT %1, c.nombre || '/' || f.ruta FROM edicion e JOIN fichero f ON f.edicion = e.id "
                           "JOIN coleccion c ON c.id = f.coleccion "
                           "WHERE e.obra = ? AND f.estado <> 'desaparecido' ORDER BY (f.id = ?) DESC, f.id")
                .arg(locationColumns),
            { id, principal }, [&](QSqlQuery &q) {
                if (row.copies++ == 0) {
                    row.file = locationFrom(q, 0);
                    row.location = q.value(8).toString().section(QLatin1Char('/'), 0, -2);
                }
                const QString format = q.value(2).toString();
                if (!formats.contains(format))
                    formats << format;
            });
        row.formats = formats.join(QStringLiteral(", "));
        rows.append(row);
    }
    return rows;
}

std::optional<BookView> Store::book(qint64 workId, BookDetail detail)
{
    const bool full = detail == BookDetail::Full;
    std::optional<BookView> view;
    run(QStringLiteral("SELECT o.id, o.titulo, coalesce(s.nombre, ''), o.posicion_serie, o.descripcion, "
                       "o.datos_incompletos, e.idioma, e.editorial, e.fecha, e.isbn, o.serie "
                       "FROM obra o LEFT JOIN serie s ON s.id = o.serie LEFT JOIN edicion e ON e.obra = o.id "
                       "WHERE o.id = ? ORDER BY (e.id = ?) DESC, e.id LIMIT 1"),
        { workId, primaryEdition(workId) }, [&](QSqlQuery &q) {
            view.emplace();
            view->workId = q.value(0).toLongLong();
            view->title = q.value(1).toString();
            view->series = q.value(2).toString();
            if (!q.value(3).isNull())
                view->seriesIndex = q.value(3).toDouble();
            view->description = q.value(4).toString();
            view->incomplete = q.value(5).toBool();
            view->language = q.value(6).toString();
            view->publisher = q.value(7).toString();
            view->date = q.value(8).toString();
            view->isbn = q.value(9).toString();
            if (!q.value(10).isNull())
                view->seriesId = q.value(10).toLongLong();
        });
    if (!view)
        return view;
    run(QStringLiteral("SELECT a.nombre, oa.papel, a.id FROM obra_autor oa JOIN autor a ON a.id = oa.autor "
                       "WHERE oa.obra = ? ORDER BY oa.papel = 'autor' DESC, oa.orden"),
        { workId }, [&](QSqlQuery &q) {
            const QString role = q.value(1).toString();
            const QString name = q.value(0).toString();
            view->authors << (role == QLatin1String("traductor") ? QCoreApplication::translate("Store", "%1 (traductor)").arg(name)
                    : role == QLatin1String("ilustrador")        ? QCoreApplication::translate("Store", "%1 (ilustrador)").arg(name)
                                                                 : name);
            view->people.append({ q.value(2).toLongLong(), name });
        });
    run(QStringLiteral("SELECT e.nombre, e.id FROM obra_etiqueta oe JOIN etiqueta e ON e.id = oe.etiqueta "
                       "WHERE oe.obra = ? ORDER BY e.clave"),
        { workId }, [&](QSqlQuery &q) {
            view->tags << q.value(0).toString();
            view->tagRefs.append({ q.value(1).toLongLong(), q.value(0).toString() });
        });
    if (full) {
        run(QStringLiteral("SELECT %1 FROM edicion e JOIN fichero f ON f.edicion = e.id "
                           "JOIN coleccion c ON c.id = f.coleccion WHERE e.obra = ? "
                           "ORDER BY f.estado = 'desaparecido', (f.id = ?) DESC, f.id LIMIT 1")
                .arg(locationColumns),
            { workId, primaryFile(workId) }, [&](QSqlQuery &q) { view->cover = locationFrom(q, 0); });
        view->duplicates = likelyDuplicatesOf(workId);
    }
    if (detail != BookDetail::DataOnly)
        run(QStringLiteral("SELECT campo FROM correccion WHERE obra = ? OR edicion = ?"),
            { workId, primaryEdition(workId) }, [&](QSqlQuery &q) { view->corrected << q.value(0).toString(); });
    run(QStringLiteral("SELECT m.campo, m.valor FROM metadato_extraido m JOIN fichero f ON f.id = m.fichero "
                       "JOIN edicion e ON e.id = f.edicion WHERE e.obra = ? AND m.campo IN ('contenido', 'valoracion') "
                       "ORDER BY m.orden"),
        { workId }, [&](QSqlQuery &q) {
            if (q.value(0).toString() == QLatin1String("contenido"))
                view->contents << q.value(1).toString();
            else
                view->rating = q.value(1).toInt();
        });
    run(QStringLiteral("SELECT f.id, c.nombre, f.ruta, f.formato, f.tamano, s.estado FROM fichero f "
                       "JOIN edicion e ON e.id = f.edicion JOIN coleccion c ON c.id = f.coleccion "
                       "JOIN fichero_estado s ON s.id = f.id WHERE e.obra = ? ORDER BY f.id"),
        { workId }, [&](QSqlQuery &q) {
            view->files.append({ q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toString(),
                q.value(3).toString(), q.value(4).toLongLong(), q.value(5).toString() });
        });
    return view;
}

QList<QList<FileView>> Store::exactDuplicates()
{
    QList<QList<FileView>> groups;
    qint64 lastHash = 0;
    qint64 lastSize = -1;
    run(QStringLiteral("SELECT f.huella_completa, f.tamano, f.id, c.nombre, f.ruta, f.formato, s.estado "
                       "FROM fichero f JOIN coleccion c ON c.id = f.coleccion JOIN fichero_estado s ON s.id = f.id "
                       "WHERE f.estado <> 'desaparecido' AND f.huella_completa IS NOT NULL AND EXISTS ("
                       "  SELECT 1 FROM fichero g WHERE g.huella_completa = f.huella_completa "
                       "  AND g.tamano = f.tamano AND g.id <> f.id AND g.estado <> 'desaparecido') "
                       "ORDER BY f.huella_completa, f.tamano, c.nombre, f.ruta"),
        {}, [&](QSqlQuery &q) {
            const qint64 hash = q.value(0).toLongLong();
            const qint64 size = q.value(1).toLongLong();
            if (groups.isEmpty() || hash != lastHash || size != lastSize)
                groups.append(QList<FileView>());
            lastHash = hash;
            lastSize = size;
            groups.last().append({ q.value(2).toLongLong(), q.value(3).toString(), q.value(4).toString(),
                q.value(5).toString(), size, q.value(6).toString() });
        });
    return groups;
}

CatalogTotals Store::totals()
{
    CatalogTotals t;
    const auto count = [&](const QString &sql) { return scalar(sql).toLongLong(); };
    t.works = countMatches({});
    t.files = count(QStringLiteral("SELECT count(*) FROM fichero WHERE estado <> 'desaparecido'"));
    t.missing = count(QStringLiteral("SELECT count(*) FROM fichero WHERE estado = 'desaparecido'"));
    t.incomplete = count(QStringLiteral("SELECT count(*) FROM obra WHERE datos_incompletos = 1 AND visible = 1"));
    t.authors = count(QStringLiteral("SELECT count(DISTINCT oa.autor) FROM obra_autor oa "
                                     "JOIN obra o ON o.id = oa.obra WHERE o.visible = 1"));
    t.issues = count(QStringLiteral("SELECT count(*) FROM incidencia"));
    const QList<QList<FileView>> groups = exactDuplicates();
    for (const QList<FileView> &group : groups)
        t.duplicateFiles += group.size() - 1;
    return t;
}

} // namespace libros
