#include "libros/Backups.hpp"

#include "CatalogFile.hpp"
#include "NativePath.hpp"
#include "libros/Errors.hpp"
#include "libros/Migrations.hpp"
#include "libros/Store.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLockFile>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTimeZone>
#include <QScopeGuard>
#include <QUuid>

#include <algorithm>
#include <system_error>
#include <zlib.h>

namespace libros {

namespace {

constexpr int keptRecent = 3; // las últimas
constexpr int keptWeeks = 4;  // y la última de cada una de las últimas semanas
constexpr qint64 day = 24 * 60 * 60;
constexpr qsizetype chunkSize = 1024 * 1024;

Error cannotMake(const QString &details)
{
    return Error(QCoreApplication::translate("Backups", "No se ha podido hacer la copia de seguridad del catálogo. Puede que no quede sitio en el disco."), details);
}

Error badBackup(const QString &details)
{
    return Error(QCoreApplication::translate("Backups", "Esta copia de seguridad está estropeada. El catálogo no se ha tocado."), details);
}

Error inUse() { return Error(QCoreApplication::translate("Backups", "El catálogo está abierto en otro programa. Ciérralo y vuelve a intentarlo."), {}, Error::Kind::Busy); }

Error cannotWrite(const QString &details)
{
    return Error(QCoreApplication::translate("Backups", "No se ha podido recuperar la copia: no se puede escribir en la carpeta del catálogo."), details);
}

Error noRoom(const QString &details)
{
    return Error(QCoreApplication::translate("Backups", "No se ha podido recuperar la copia. Comprueba que queda sitio en el disco."), details);
}

bool isCancelled(const std::atomic<bool> *cancel) { return cancel && *cancel; }

// En formato gzip: se puede abrir con cualquier otro programa.
bool compressFile(const QString &from, const QString &to, const std::atomic<bool> *cancel)
{
    QFile in(from), out(to);
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw cannotMake(in.errorString() + QLatin1Char(' ') + out.errorString());
    z_stream s {};
    // Nivel 1: con el 6 tarda el triple y apenas ocupa menos.
    if (deflateInit2(&s, 1, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        throw cannotMake(QStringLiteral("deflateInit2"));
    struct End {
        z_stream &s;
        ~End() { deflateEnd(&s); }
    } end { s };
    QByteArray output(chunkSize, Qt::Uninitialized);
    int status = Z_OK;
    while (status != Z_STREAM_END) {
        if (isCancelled(cancel))
            return false;
        QByteArray input = in.read(chunkSize);
        if (in.error() != QFile::NoError)
            throw cannotMake(in.errorString());
        const bool last = in.atEnd();
        s.next_in = reinterpret_cast<Bytef *>(input.data());
        s.avail_in = static_cast<uInt>(input.size());
        do {
            s.next_out = reinterpret_cast<Bytef *>(output.data());
            s.avail_out = static_cast<uInt>(output.size());
            status = deflate(&s, last ? Z_FINISH : Z_NO_FLUSH);
            const qint64 produced = output.size() - qint64(s.avail_out);
            if (status == Z_STREAM_ERROR || out.write(output.constData(), produced) != produced)
                throw cannotMake(out.errorString());
        } while (s.avail_out == 0);
    }
    if (!syncFile(out))
        throw cannotMake(out.errorString());
    out.close();
    if (out.error() != QFile::NoError)
        throw cannotMake(out.errorString());
    return true;
}

// gzip lleva una suma de comprobación: si se descomprime entera, es que está bien. Sin destino,
// solo se comprueba.
bool expandFile(const QString &from, QFile *to, const std::atomic<bool> *cancel)
{
    QFile in(from);
    if (!in.open(QIODevice::ReadOnly))
        throw badBackup(in.errorString());
    z_stream s {};
    if (inflateInit2(&s, 15 + 16) != Z_OK)
        throw badBackup(QStringLiteral("inflateInit2"));
    struct End {
        z_stream &s;
        ~End() { inflateEnd(&s); }
    } end { s };
    QByteArray output(chunkSize, Qt::Uninitialized);
    int status = Z_OK;
    while (status != Z_STREAM_END) {
        if (isCancelled(cancel))
            return false;
        QByteArray input = in.read(chunkSize);
        if (input.isEmpty())
            throw badBackup(QStringLiteral("truncada"));
        s.next_in = reinterpret_cast<Bytef *>(input.data());
        s.avail_in = static_cast<uInt>(input.size());
        do {
            s.next_out = reinterpret_cast<Bytef *>(output.data());
            s.avail_out = static_cast<uInt>(output.size());
            status = inflate(&s, Z_NO_FLUSH);
            if (status != Z_OK && status != Z_STREAM_END && status != Z_BUF_ERROR)
                throw badBackup(QStringLiteral("inflate %1").arg(status));
            const qint64 produced = output.size() - qint64(s.avail_out);
            if (to && to->write(output.constData(), produced) != produced)
                throw noRoom(to->errorString());
        } while (s.avail_out == 0 && status != Z_STREAM_END);
    }
    return true;
}

// Un catálogo apartado está tal cual, sin comprimir.
bool isPlainCatalog(const QString &path) { return inspectCatalog(path) == CatalogState::Catalog; }

void copyPlain(const QString &from, QFile &to)
{
    QFile in(from);
    if (!in.open(QIODevice::ReadOnly))
        throw badBackup(in.errorString());
    while (!in.atEnd()) {
        const QByteArray data = in.read(chunkSize);
        if (in.error() != QFile::NoError)
            throw badBackup(in.errorString());
        if (to.write(data) != data.size())
            throw noRoom(to.errorString());
    }
}

// Una conexión aparte, que se cierra al acabar.
class Connection {
public:
    explicit Connection(const QString &path, const QString &options = {})
        : name_(QStringLiteral("copias-") + QUuid::createUuid().toString(QUuid::WithoutBraces))
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name_);
        db.setDatabaseName(path);
        db.setConnectOptions(options);
        open_ = db.open();
    }
    ~Connection()
    {
        QSqlDatabase::database(name_, false).close();
        QSqlDatabase::removeDatabase(name_);
    }
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;

    bool isOpen() const { return open_; }
    // El primer valor de la primera fila; nada si falla, y el código del error en `error`.
    QVariant value(const QString &sql)
    {
        QSqlQuery query(QSqlDatabase::database(name_, false));
        const bool ok = query.exec(sql);
        error = ok ? QString() : query.lastError().nativeErrorCode();
        return ok && query.next() ? query.value(0) : QVariant();
    }

    QString error;

private:
    QString name_;
    bool open_ = false;
};

// ¿Es un catálogo entero?
void checkCatalogFile(const QString &path)
{
    Connection db(path);
    if (!db.isOpen() || db.value(QStringLiteral("PRAGMA quick_check(1)")).toString() != QLatin1String("ok")
        || db.value(QStringLiteral("PRAGMA application_id")).toInt() != catalogApplicationId)
        throw badBackup(path);
}

// ¿Y de una versión que este programa entiende?
void checkVersion(const QString &path)
{
    Connection db(path);
    if (db.value(QStringLiteral("PRAGMA user_version")).toInt() > builtInMigrations().last().version)
        throw Error(QCoreApplication::translate("Backups", "Esta copia de seguridad es de una versión más moderna del programa. Actualiza el programa para usarla."));
}

bool moveOver(const QString &from, const QString &to, QString *why = nullptr)
{
    std::error_code error;
    std::filesystem::rename(toNativePath(from), toNativePath(to), error);
    if (error && why)
        *why = QString::fromStdString(error.message());
    return !error;
}

// El mismo fichero con otro nombre, o una copia si el sistema de ficheros no sabe hacerlo.
void keepAs(const QString &from, const QString &to)
{
    std::error_code error;
    std::filesystem::create_hard_link(toNativePath(from), toNativePath(to), error);
    if (!error)
        return;
    if (!QFile::copy(from, to)) {
        QFile::remove(to);
        throw cannotWrite(to);
    }
    QFile copy(to);
    if (copy.open(QIODevice::ReadWrite))
        syncFile(copy);
}

const QString dateFormat() { return QStringLiteral("yyyyMMdd-HHmmss"); }

} // namespace

Backups::Backups(const QString &catalogPath)
    : catalog_(QFileInfo(catalogPath).absoluteFilePath())
    , folder_(QFileInfo(catalogPath).absolutePath() + QStringLiteral("/copias"))
{
}

namespace {

// Los ficheros de una carpeta cuyo nombre tiene la fecha donde dice el patrón.
QList<Backup> datedFiles(const QString &folder, const QRegularExpression &name)
{
    QList<Backup> found;
    const QFileInfoList files = QDir(folder).entryInfoList(QDir::Files | QDir::NoSymLinks);
    for (const QFileInfo &file : files) {
        const auto m = name.match(file.fileName());
        if (!m.hasMatch())
            continue;
        const QDateTime read = QDateTime::fromString(m.captured(1), dateFormat());
        const QDateTime when(read.date(), read.time(), QTimeZone::utc());
        if (when.isValid())
            found.append({ file.absoluteFilePath(), when, file.size() });
    }
    std::sort(found.begin(), found.end(), [](const Backup &a, const Backup &b) { return a.when > b.when; });
    return found;
}

// Con un margen, por los pequeños ajustes del reloj.
bool isFromTheFuture(const Backup &backup, const QDateTime &now) { return now.secsTo(backup.when) > day; }

} // namespace

QList<Backup> Backups::copies() const
{
    // Solo lo que ha hecho el programa: nada de lo que haya puesto ahí otro se toca.
    return datedFiles(folder_, QRegularExpression(QStringLiteral("^%1-(\\d{8}-\\d{6})\\.sqlite\\.gz$")
            .arg(QRegularExpression::escape(QFileInfo(catalog_).completeBaseName()))));
}

QList<Backup> Backups::asides() const
{
    const QFileInfo catalog(realCatalogPath(catalog_));
    QList<Backup> found = datedFiles(catalog.absolutePath(), QRegularExpression(QStringLiteral("^%1\\.antes-de-recuperar-(\\d{8}-\\d{6})(-\\d+)?$")
            .arg(QRegularExpression::escape(catalog.fileName()))));
    // El que apartaban las versiones anteriores, que no llevaba fecha.
    const QFileInfo old(catalog.absoluteFilePath() + QStringLiteral(".antes-de-recuperar"));
    if (old.isFile() && !old.isSymbolicLink())
        found.append({ old.absoluteFilePath(), old.lastModified().toUTC(), old.size() });
    for (Backup &b : found)
        b.aside = true;
    return found;
}

QList<Backup> Backups::list() const
{
    QList<Backup> all = copies() + asides();
    std::stable_sort(all.begin(), all.end(), [](const Backup &a, const Backup &b) { return a.when > b.when; });
    return all;
}

bool Backups::isDue(const QDateTime &now) const
{
    QList<Backup> past = copies();
    // Si el reloj del ordenador estuvo adelantado, o ahora está atrasado, hay copias «del futuro»: no
    // cuentan, que si no se quedaría sin copias hasta que llegara esa fecha.
    past.removeIf([&](const Backup &b) { return isFromTheFuture(b, now); });
    if (past.isEmpty())
        return true;
    const QDateTime last = past.first().when;
    if (std::abs(last.secsTo(now)) < day)
        return false;
    const QFileInfo catalog(catalog_), journal(realCatalogPath(catalog_) + QStringLiteral("-wal"));
    return catalog.lastModified() > last || (journal.exists() && journal.size() > 0 && journal.lastModified() > last);
}

QString Backups::make(Store &store, const QDateTime &now, const std::atomic<bool> *cancel)
{
    if (!QDir().mkpath(folder_))
        throw cannotMake(folder_);
    QLockFile lock(folder_ + QStringLiteral("/.bloqueo"));
    if (!acquireLock(lock, 0)) {
        if (lock.error() != QLockFile::LockFailedError)
            throw cannotMake(lock.fileName());
        return {};
    }

    const QString base = folder_ + QLatin1Char('/') + QFileInfo(catalog_).completeBaseName() + QLatin1Char('-')
        + now.toUTC().toString(dateFormat()) + QStringLiteral(".sqlite");
    const QString plain = base + QStringLiteral(".parcial");
    const QString packed = base + QStringLiteral(".gz.parcial");
    // Los restos de una copia que se quedó a medias.
    const QRegularExpression leftover(QStringLiteral("^%1-\\d{8}-\\d{6}\\.sqlite(\\.gz)?(\\.parcial)+(-journal)?$")
            .arg(QRegularExpression::escape(QFileInfo(catalog_).completeBaseName())));
    const QStringList files = QDir(folder_).entryList(QDir::Files | QDir::NoSymLinks);
    for (const QString &name : files) {
        if (leftover.match(name).hasMatch())
            QFile::remove(folder_ + QLatin1Char('/') + name);
    }

    struct Cleaner {
        QStringList paths;
        ~Cleaner()
        {
            for (const QString &p : paths)
                QFile::remove(p);
        }
    } cleaner { { plain, packed } };

    try {
        store.backupTo(plain);
        checkCatalogFile(plain);
    } catch (const Error &e) {
        throw cannotMake(e.details());
    }
    if (isCancelled(cancel) || !compressFile(plain, packed, cancel) || !expandFile(packed, nullptr, cancel))
        return {};
    const QString final = base + QStringLiteral(".gz");
    QFile::remove(final);
    if (!QFile::rename(packed, final))
        throw cannotMake(final);
    syncFolder(folder_);
    rotate(now);
    return final;
}

void Backups::rotate(const QDateTime &now) const
{
    QSet<QString> weeks;
    int position = 0;
    const QList<Backup> all = copies();
    for (const Backup &b : all) {
        // Las «del futuro» ni se borran ni ocupan el sitio de las demás: con el reloj atrasado, son las
        // buenas. No se acumulan: cuando se hicieron, también había rotación.
        if (isFromTheFuture(b, now))
            continue;
        int year = 0;
        const int number = b.when.date().weekNumber(&year);
        const QString week = QStringLiteral("%1-%2").arg(year).arg(number);
        const bool newWeek = !weeks.contains(week) && weeks.size() < keptWeeks;
        if (newWeek)
            weeks.insert(week);
        if (position++ >= keptRecent && !newWeek)
            QFile::remove(b.path);
    }
}

QString Backups::restore(const QString &backup) const
{
    const QString catalog = realCatalogPath(catalog_);
    const auto notOurs = [&] { return Error(QCoreApplication::translate("Store", "El fichero no es un catálogo de Libros."), catalog); };
    // Lo que se aparta tiene que ser un catálogo. Si está tan estropeado que no se sabe, lo es si el
    // programa le ha hecho copias.
    const CatalogState state = inspectCatalog(catalog);
    if (state == CatalogState::Foreign || ((state == CatalogState::Unknown || state == CatalogState::Empty) && !hasAny()))
        throw notOurs();

    QLockFile lock(catalogLockPath(catalog));
    if (!acquireLock(lock, 2000))
        throw lock.error() == QLockFile::LockFailedError ? inUse() : cannotWrite(lock.fileName());

    // Primero la copia entera y comprobada, al lado; el catálogo no se toca hasta el final.
    const QString fresh = catalog + QStringLiteral(".recuperado.parcial");
    const auto removeFresh = qScopeGuard([&] {
        for (const char *extra : { "", "-journal", "-wal", "-shm" })
            QFile::remove(fresh + QLatin1String(extra));
    });
    {
        QFile out(fresh);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
            throw cannotWrite(out.errorString());
        if (isPlainCatalog(backup))
            copyPlain(backup, out);
        else
            expandFile(backup, &out, nullptr);
        if (!out.flush())
            throw noRoom(out.errorString());
    }
    checkCatalogFile(fresh);
    checkVersion(fresh);
    {
        QFile out(fresh);
        if (!out.open(QIODevice::ReadWrite) || !syncFile(out))
            throw noRoom(out.errorString());
    }

    const bool present = QFile::exists(catalog);
    if (present) {
        // ¿Lo tiene abierto alguien más? Si está estropeado, se sigue: para eso es la copia.
        Connection current(catalog, QStringLiteral("QSQLITE_BUSY_TIMEOUT=2000"));
        const auto check = [&] {
            const int code = current.error.toInt() & 0xff;
            if (code == 5 || code == 6)
                throw inUse();
            return code == 0;
        };
        current.value(QStringLiteral("PRAGMA locking_mode = EXCLUSIVE"));
        const int version = current.value(QStringLiteral("PRAGMA user_version")).toInt();
        if (check() && version > builtInMigrations().last().version)
            throw Error(QCoreApplication::translate("Store", "El catálogo es de una versión más moderna del programa. Actualiza el programa para abrirlo."), catalog, Error::Kind::Newer);
        current.value(QStringLiteral("BEGIN EXCLUSIVE"));
        check();
        current.value(QStringLiteral("COMMIT"));
        // Que todo quede en un solo fichero, para apartarlo entero.
        current.value(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"));
        check();
    }
    if (!present) {
        QString why;
        if (!moveOver(fresh, catalog, &why))
            throw cannotWrite(why);
        syncFolder(QFileInfo(catalog).absolutePath());
        return {};
    }

    const QString stamp = catalog + QStringLiteral(".antes-de-recuperar-") + QDateTime::currentDateTimeUtc().toString(dateFormat());
    QString aside = stamp;
    for (int i = 2; QFile::exists(aside); ++i)
        aside = QStringLiteral("%1-%2").arg(stamp).arg(i);
    const QString journal = catalog + QStringLiteral("-wal");
    const QString asideJournal = aside + QStringLiteral("-wal");
    // Con un segundo nombre para el de ahora, poner el nuevo encima es un solo paso: en ningún momento
    // falta el catálogo, se cierre el programa cuando se cierre.
    auto undo = qScopeGuard([&] {
        if (!QFile::exists(journal) && QFile::exists(asideJournal))
            moveOver(asideJournal, journal);
        QFile::remove(asideJournal);
        QFile::remove(aside);
    });
    keepAs(catalog, aside);
    // El diario, si queda, es del de ahora: con el nuevo lo estropearía.
    if (QFileInfo(journal).size() > 0 && QFileInfo(journal).isFile())
        keepAs(journal, asideJournal);
    for (const QString &extra : { journal, catalog + QStringLiteral("-shm") }) {
        if (QFileInfo::exists(extra) && !QFile::remove(extra))
            throw cannotWrite(extra);
    }
    QString why;
    if (!moveOver(fresh, catalog, &why))
        throw cannotWrite(why);
    undo.dismiss();
    syncFolder(QFileInfo(catalog).absolutePath());
    return aside;
}

} // namespace libros
