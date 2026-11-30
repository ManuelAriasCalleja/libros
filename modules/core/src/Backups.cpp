#include "libros/Backups.hpp"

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
    if (!out.flush())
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
                throw Error(QCoreApplication::translate("Backups", "No se ha podido recuperar la copia. Comprueba que queda sitio en el disco."), to->errorString());
        } while (s.avail_out == 0 && status != Z_STREAM_END);
    }
    return true;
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

void replaceFile(const QString &from, const QString &to)
{
    std::error_code error;
    std::filesystem::rename(toNativePath(from), toNativePath(to), error);
    if (error)
        throw Error(QCoreApplication::translate("Backups", "No se ha podido recuperar la copia: no se puede escribir en la carpeta del catálogo."),
            QString::fromStdString(error.message()));
}

const QString dateFormat() { return QStringLiteral("yyyyMMdd-HHmmss"); }

} // namespace

Backups::Backups(const QString &catalogPath)
    : catalog_(QFileInfo(catalogPath).absoluteFilePath())
    , folder_(QFileInfo(catalogPath).absolutePath() + QStringLiteral("/copias"))
{
}

QList<Backup> Backups::list() const
{
    // Solo lo que ha hecho el programa: nada de lo que haya puesto ahí otro se toca.
    const QRegularExpression name(QStringLiteral("^%1-(\\d{8}-\\d{6})\\.sqlite\\.gz$")
            .arg(QRegularExpression::escape(QFileInfo(catalog_).completeBaseName())));
    QList<Backup> all;
    const QFileInfoList files = QDir(folder_).entryInfoList(QDir::Files | QDir::NoSymLinks);
    for (const QFileInfo &file : files) {
        const auto m = name.match(file.fileName());
        if (!m.hasMatch())
            continue;
        const QDateTime read = QDateTime::fromString(m.captured(1), dateFormat());
        const QDateTime when(read.date(), read.time(), QTimeZone::utc());
        if (when.isValid())
            all.append({ file.absoluteFilePath(), when, file.size() });
    }
    std::sort(all.begin(), all.end(), [](const Backup &a, const Backup &b) { return a.when > b.when; });
    return all;
}

bool Backups::isDue(const QDateTime &now) const
{
    const QList<Backup> all = list();
    if (all.isEmpty())
        return true;
    // Si el reloj del ordenador estuvo adelantado, la última puede ser «del futuro».
    const QDateTime last = all.first().when;
    if (std::abs(last.secsTo(now)) < day)
        return false;
    const QFileInfo catalog(catalog_), journal(catalog_ + QStringLiteral("-wal"));
    return catalog.lastModified() > last || (journal.exists() && journal.size() > 0 && journal.lastModified() > last)
        || last > now;
}

QString Backups::make(Store &store, const QDateTime &now, const std::atomic<bool> *cancel)
{
    if (!QDir().mkpath(folder_))
        throw cannotMake(folder_);
    QLockFile lock(folder_ + QStringLiteral("/.bloqueo"));
    lock.setStaleLockTime(0);
    if (!lock.tryLock(0))
        return {};

    const QString base = folder_ + QLatin1Char('/') + QFileInfo(catalog_).completeBaseName() + QLatin1Char('-')
        + now.toUTC().toString(dateFormat()) + QStringLiteral(".sqlite");
    const QString plain = base + QStringLiteral(".parcial");
    const QString packed = base + QStringLiteral(".gz.parcial");
    // Los restos de una copia que se quedó a medias.
    const QStringList stale = QDir(folder_).entryList({ QFileInfo(catalog_).completeBaseName() + QStringLiteral("-*.parcial"),
                                                          QFileInfo(catalog_).completeBaseName() + QStringLiteral("-*.parcial-journal") },
        QDir::Files | QDir::NoSymLinks);
    for (const QString &name : stale)
        QFile::remove(folder_ + QLatin1Char('/') + name);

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
    rotate();
    return final;
}

void Backups::rotate() const
{
    QSet<QString> weeks;
    int position = 0;
    const QList<Backup> all = list();
    for (const Backup &b : all) {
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
    QLockFile lock(catalog_ + QStringLiteral(".bloqueo"));
    lock.setStaleLockTime(0);
    const Error inUse(QCoreApplication::translate("Backups", "El catálogo está abierto en otro programa. Ciérralo y vuelve a intentarlo."));
    if (!lock.tryLock(2000))
        throw inUse;

    // Primero la copia entera y comprobada, al lado; el catálogo no se toca hasta el final.
    const QString fresh = catalog_ + QStringLiteral(".recuperado.parcial");
    struct Cleaner {
        QString path;
        ~Cleaner()
        {
            QFile::remove(path);
            QFile::remove(path + QStringLiteral("-journal"));
        }
    } cleaner { fresh };
    {
        QFile out(fresh);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
            throw Error(QCoreApplication::translate("Backups", "No se ha podido recuperar la copia: no se puede escribir en la carpeta del catálogo."), out.errorString());
        expandFile(backup, &out, nullptr);
        if (!out.flush())
            throw Error(QCoreApplication::translate("Backups", "No se ha podido recuperar la copia. Comprueba que queda sitio en el disco."), out.errorString());
    }
    checkCatalogFile(fresh);
    checkVersion(fresh);

    const QString aside = catalog_ + QStringLiteral(".antes-de-recuperar");
    const QStringList extras { QStringLiteral("-wal"), QStringLiteral("-shm") };
    if (QFile::exists(catalog_)) {
        {
            // ¿Lo tiene abierto alguien más? Si está estropeado, se sigue: para eso es la copia.
            Connection current(catalog_, QStringLiteral("QSQLITE_BUSY_TIMEOUT=2000"));
            current.value(QStringLiteral("PRAGMA locking_mode = EXCLUSIVE"));
            current.value(QStringLiteral("BEGIN EXCLUSIVE"));
            if (current.error == QLatin1String("5") || current.error == QLatin1String("6"))
                throw inUse;
            current.value(QStringLiteral("COMMIT"));
            // Que todo quede en un solo fichero, para apartarlo entero.
            current.value(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"));
        }
        for (const QString &extra : extras)
            QFile::remove(aside + extra);
        replaceFile(catalog_, aside);
        for (const QString &extra : extras) {
            if (QFile::exists(catalog_ + extra))
                replaceFile(catalog_ + extra, aside + extra);
        }
    }
    try {
        replaceFile(fresh, catalog_);
    } catch (const Error &) {
        // Se deja todo como estaba.
        std::error_code ignored;
        for (const QString &extra : QStringList { QString() } + extras)
            std::filesystem::rename(toNativePath(aside + extra), toNativePath(catalog_ + extra), ignored);
        throw;
    }
    return QFile::exists(aside) ? aside : QString();
}

} // namespace libros
