#include "CalibreSource.hpp"

#include "OpfParser.hpp"
#include "libros/Hash.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"
#include "libros/WatchedFile.hpp"

#include <QFile>
#include <QHash>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUrl>
#include <QUuid>

#include <cmath>
#include <functional>
#include <initializer_list>
#include <stdexcept>

namespace libros::formats {

namespace {

const QString databaseName = QStringLiteral("metadata.db");
const QString opfName = QStringLiteral("metadata.opf");
const QString coverName = QStringLiteral("cover.jpg");
constexpr qint64 maxOpf = 4 * 1024 * 1024;
constexpr int maxRows = 5'000'000;

QString folderOf(const QString &path)
{
    const qsizetype slash = path.lastIndexOf(QLatin1Char('/'));
    return slash < 0 ? QString() : path.left(slash + 1);
}

QString stemOf(const QString &path)
{
    const QString name = path.mid(path.lastIndexOf(QLatin1Char('/')) + 1);
    const qsizetype dot = name.lastIndexOf(QLatin1Char('.'));
    return dot > 0 ? name.left(dot) : name;
}

quint64 signatureOf(const BookMetadata &m)
{
    QStringList all { m.title, m.series, m.seriesIndex ? QString::number(*m.seriesIndex) : QString(), m.language,
        m.isbn, m.publisher, m.date, m.description, m.rating ? QString::number(*m.rating) : QString() };
    for (const Contributor &c : m.contributors)
        all << c.name << c.fileAs;
    all << m.tags;
    const QByteArray bytes = all.join(QChar(0x1F)).toUtf8();
    return xxh64(bytes.constData(), size_t(bytes.size())) | 1; // nunca 0, que es «no dice nada»
}

// Lo único que ejecuta SQL fuera de `Store`, y sobre una base de datos ajena. Se abre con
// «immutable», que no crea ningún fichero auxiliar ni pone candados: en una colección no se
// escribe nada (E-11). A cambio, si Calibre la está cambiando en ese momento se puede leer a
// medias; lo que no cuadre se corrige solo en el siguiente escaneo.
class CalibreDatabase {
public:
    explicit CalibreDatabase(const QString &path)
        : name_(QStringLiteral("calibre-") + QUuid::createUuid().toString(QUuid::WithoutBraces))
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name_);
        db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY;QSQLITE_OPEN_URI"));
        db.setDatabaseName(uriOf(path));
        ok_ = db.open();
    }

    ~CalibreDatabase()
    {
        {
            QSqlDatabase db = QSqlDatabase::database(name_, false);
            db.close();
        }
        QSqlDatabase::removeDatabase(name_);
    }

    CalibreDatabase(const CalibreDatabase &) = delete;
    CalibreDatabase &operator=(const CalibreDatabase &) = delete;

    // Con cuatro barras si es una carpeta de red: con dos, SQLite toma el servidor por otra cosa.
    static QString uriOf(const QString &path)
    {
        const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(path, "/:"));
        return QStringLiteral("file://") + (encoded.startsWith(QLatin1Char('/')) ? QString() : QStringLiteral("/")) + encoded
            + QStringLiteral("?immutable=1");
    }

    // Solo las tablas de verdad: una vista puede estar hecha para no acabar nunca.
    bool hasTables(std::initializer_list<const char *> names)
    {
        for (const char *name : names) {
            QSqlQuery query(QSqlDatabase::database(name_, false));
            query.prepare(QStringLiteral("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = ?"));
            query.addBindValue(QString::fromLatin1(name));
            if (!ok_ || !query.exec() || !query.next())
                return false;
        }
        return true;
    }

    // Las versiones antiguas de Calibre no tienen todas las tablas: lo que no hay, no se lee.
    void eachIf(std::initializer_list<const char *> tables, const char *sql, const std::function<void(const QSqlQuery &)> &row)
    {
        if (hasTables(tables))
            each(sql, row);
    }

    void each(const char *sql, const std::function<void(const QSqlQuery &)> &row)
    {
        QSqlQuery query(QSqlDatabase::database(name_, false));
        query.setForwardOnly(true);
        if (!ok_ || !query.exec(QString::fromUtf8(sql)))
            throw std::runtime_error("no se puede leer la base de datos de Calibre");
        int rows = 0;
        while (query.next()) {
            if (++rows > maxRows)
                throw std::runtime_error("la base de datos de Calibre es desmesurada");
            row(query);
        }
        if (query.lastError().isValid())
            throw std::runtime_error("la base de datos de Calibre está estropeada");
    }

private:
    QString name_;
    bool ok_ = false;
};

struct Known {
    BookMetadata metadata;
    quint64 signature;
};

// Todos los libros de una biblioteca. La clave es la ruta del fichero, como en el catálogo.
QHash<QString, Known> readLibrary(const QString &file, const QString &folder)
{
    QHash<qint64, BookMetadata> books;
    QHash<qint64, QString> paths;
    CalibreDatabase db(file);
    if (!db.hasTables({ "books", "data" }))
        throw std::runtime_error("no es la base de datos de Calibre");
    db.each("SELECT id, title, pubdate, series_index, path FROM books", [&](const QSqlQuery &q) {
        BookMetadata m;
        m.title = q.value(1).toString().simplified();
        m.date = normalizeDate(q.value(2).toString());
        if (const double index = q.value(3).toDouble(); std::isfinite(index))
            m.seriesIndex = index;
        books.insert(q.value(0).toLongLong(), m);
        paths.insert(q.value(0).toLongLong(), q.value(4).toString());
    });
    const auto with = [&](const QSqlQuery &q, const std::function<void(BookMetadata &)> &action) {
        if (const auto it = books.find(q.value(0).toLongLong()); it != books.end())
            action(*it);
    };
    db.eachIf({ "authors", "books_authors_link" }, "SELECT l.book, a.name, a.sort FROM books_authors_link l JOIN authors a ON a.id = l.author ORDER BY l.id",
        [&](const QSqlQuery &q) {
            with(q, [&](BookMetadata &m) {
                // Calibre guarda las comas de los nombres como barras.
                m.contributors.append({ q.value(1).toString().replace(QLatin1Char('|'), QLatin1Char(',')),
                    q.value(2).toString().replace(QLatin1Char('|'), QLatin1Char(',')), Role::Author });
            });
        });
    db.eachIf({ "series", "books_series_link" }, "SELECT l.book, s.name FROM books_series_link l JOIN series s ON s.id = l.series",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.series = q.value(1).toString(); }); });
    db.eachIf({ "tags", "books_tags_link" }, "SELECT l.book, t.name FROM books_tags_link l JOIN tags t ON t.id = l.tag ORDER BY l.id",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) {
            if (const QString tag = q.value(1).toString().simplified(); !tag.isEmpty())
                m.tags << tag;
        }); });
    db.eachIf({ "publishers", "books_publishers_link" }, "SELECT l.book, p.name FROM books_publishers_link l JOIN publishers p ON p.id = l.publisher",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.publisher = q.value(1).toString(); }); });
    db.eachIf({ "languages", "books_languages_link" }, "SELECT l.book, g.lang_code FROM books_languages_link l JOIN languages g ON g.id = l.lang_code "
            "ORDER BY l.item_order",
        [&](const QSqlQuery &q) {
            with(q, [&](BookMetadata &m) {
                if (m.language.isEmpty())
                    m.language = normalizeLanguage(q.value(1).toString());
            });
        });
    db.eachIf({ "comments" }, "SELECT book, text FROM comments",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.description = stripHtml(q.value(1).toString()); }); });
    db.eachIf({ "identifiers" }, "SELECT book, val FROM identifiers WHERE type = 'isbn'",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.isbn = normalizeIsbn(q.value(1).toString()); }); });
    db.eachIf({ "ratings", "books_ratings_link" }, "SELECT l.book, r.rating FROM books_ratings_link l JOIN ratings r ON r.id = l.rating WHERE r.rating > 0",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.rating = q.value(1).toInt(); }); });

    QHash<qint64, quint64> signatures;
    for (auto it = books.begin(); it != books.end(); ++it) {
        if (it->series.isEmpty())
            it->seriesIndex.reset(); // sin serie, Calibre pone un 1
        signatures.insert(it.key(), signatureOf(*it));
    }
    QHash<QString, Known> byPath;
    db.each("SELECT book, name, format FROM data", [&](const QSqlQuery &q) {
        const qint64 id = q.value(0).toLongLong();
        if (!books.contains(id))
            return;
        const QString path = folder + paths.value(id) + QLatin1Char('/') + q.value(1).toString() + QLatin1Char('.')
            + q.value(2).toString().toLower();
        byPath.insert(pathKey(path), { books.value(id), signatures.value(id) });
    });
    return byPath;
}

class CalibreMetadata : public ExternalMetadata {
public:
    CalibreMetadata(const QString &root, const WalkResult &walk)
        : root_(root)
    {
        for (const WalkEntry &entry : walk.sidecars) {
            const QString name = entry.path.mid(entry.path.lastIndexOf(QLatin1Char('/')) + 1);
            if (name.compare(databaseName, Qt::CaseInsensitive) == 0) {
                // Un metadata.db puede no ser de Calibre, o estar estropeado: sus libros se
                // catalogan igual, con los demás metadatos.
                // Que no se pueda abrir ahora no es que no diga nada: vale lo que se sabía de sus libros.
                if (!canRead(root_ + QLatin1Char('/') + entry.path)) {
                    unknown_ << pathKey(folderOf(entry.path));
                    unreadable_ << entry.path;
                    continue;
                }
                try {
                    library_.insert(readLibrary(root_ + QLatin1Char('/') + entry.path, folderOf(entry.path)));
                } catch (const std::exception &) {
                    unreadable_ << entry.path;
                }
            } else if (name.compare(coverName, Qt::CaseInsensitive) == 0) {
                const qint64 facts[2] { entry.size, entry.mtimeMs };
                covers_.insert(pathKey(folderOf(entry.path)), xxh64(facts, sizeof facts));
            } else {
                const qint64 facts[2] { entry.size, entry.mtimeMs };
                opfs_.insert(pathKey(entry.path), { entry.path, xxh64(facts, sizeof facts) | 1, entry.size });
            }
        }
        // Cuántos libros distintos hay en cada carpeta que tiene un metadata.opf.
        QHash<QString, QSet<QString>> stems;
        for (const WalkEntry &entry : walk.files)
            stems[pathKey(folderOf(entry.path))].insert(pathKey(stemOf(entry.path)));
        for (auto it = stems.cbegin(); it != stems.cend(); ++it) {
            if (it->size() > 1)
                shared_.insert(it.key());
        }
        // En una carpeta con varios libros, el metadata.opf solo vale para el que se llame así.
        for (const QString &folder : std::as_const(shared_)) {
            const auto opf = opfs_.constFind(folder + opfName);
            if (opf == opfs_.constEnd())
                continue;
            bool failed = false;
            const std::optional<BookMetadata> m = readOpf(*opf, failed);
            sharedTitles_.insert(folder, m ? fold(m->title) : QString());
            if (failed)
                unknown_ << folder;
        }
    }

    quint64 signature(const QString &bookPath) const override
    {
        quint64 s = 0;
        if (const auto it = library_.constFind(pathKey(bookPath)); it != library_.constEnd())
            s = it->signature;
        else if (const Opf *opf = opfFor(bookPath))
            s = opf->signature;
        if (!s)
            return 0;
        // Si Calibre cambia la portada, también es otra cosa.
        const quint64 cover = covers_.value(pathKey(folderOf(bookPath)));
        return cover ? (s ^ (cover << 1)) | 1 : s;
    }

    std::optional<BookMetadata> metadata(const QString &bookPath, bool &failed) const override
    {
        // La base de datos manda sobre el OPF, que es una copia que Calibre hace de ella.
        if (const auto it = library_.constFind(pathKey(bookPath)); it != library_.constEnd())
            return it->metadata;
        const Opf *opf = opfFor(bookPath);
        return opf ? readOpf(*opf, failed) : std::nullopt;
    }

    bool unknown(const QString &bookPath) const override
    {
        if (unknown_.isEmpty())
            return false;
        // La biblioteca puede estar en cualquiera de las carpetas que lo contienen.
        const QString key = pathKey(bookPath);
        if (unknown_.contains(QString()))
            return true;
        for (qsizetype at = key.indexOf(QLatin1Char('/')); at >= 0; at = key.indexOf(QLatin1Char('/'), at + 1)) {
            if (unknown_.contains(key.left(at + 1)))
                return true;
        }
        return false;
    }

    QStringList unreadable() const override { return unreadable_; }

private:
    struct Opf {
        QString path;
        quint64 signature;
        qint64 size;
    };

    static bool canRead(const QString &path)
    {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) && (file.size() == 0 || !file.read(16).isEmpty());
    }

    std::optional<BookMetadata> readOpf(const Opf &opf, bool &failed) const
    {
        if (opf.size > maxOpf)
            return std::nullopt;
        WatchedFile file(root_ + QLatin1Char('/') + opf.path);
        if (!file.open(QIODevice::ReadOnly)) {
            failed = true;
            return std::nullopt;
        }
        const QByteArray data = file.readAll();
        if (file.failed) {
            failed = true;
            return std::nullopt;
        }
        BookMetadata m = parseOpf(data).metadata;
        m.coverPath.clear(); // se refiere a un fichero de la carpeta, no a uno de dentro del libro
        return m.title.isEmpty() ? std::nullopt : std::optional(m);
    }

    // «Libro.opf» al lado de «Libro.epub», o el metadata.opf de la carpeta, si es de este libro.
    const Opf *opfFor(const QString &bookPath) const
    {
        const QString folder = folderOf(bookPath);
        if (const auto own = opfs_.constFind(pathKey(folder + stemOf(bookPath) + QStringLiteral(".opf"))); own != opfs_.constEnd())
            return &*own;
        const QString key = pathKey(folder);
        const auto it = opfs_.constFind(key + opfName);
        if (it == opfs_.constEnd())
            return nullptr;
        if (shared_.contains(key)) {
            const QString title = sharedTitles_.value(key);
            const QString stem = fold(stemOf(bookPath));
            if (title.isEmpty() || (!stem.contains(title) && !title.contains(stem)))
                return nullptr;
        }
        return &*it;
    }

    QString root_;
    QHash<QString, Known> library_;
    QHash<QString, Opf> opfs_;
    QSet<QString> shared_;
    QHash<QString, QString> sharedTitles_; // de las anteriores, el título que dice su metadata.opf
    QHash<QString, quint64> covers_;
    QSet<QString> unknown_; // carpetas de las que no se ha podido leer lo que dice Calibre
    QStringList unreadable_;
};

class CalibreSource : public MetadataSource {
public:
    QString id() const override { return QStringLiteral("calibre"); }

    bool isSidecar(const QString &fileName) const override
    {
        return fileName.compare(databaseName, Qt::CaseInsensitive) == 0
            || fileName.compare(coverName, Qt::CaseInsensitive) == 0
            || fileName.endsWith(QLatin1String(".opf"), Qt::CaseInsensitive);
    }

    QString coverFileName() const override { return coverName; }

    std::unique_ptr<ExternalMetadata> open(const QString &root, const WalkResult &walk) const override
    {
        return std::make_unique<CalibreMetadata>(root, walk);
    }
};

} // namespace

std::unique_ptr<MetadataSource> makeCalibreSource() { return std::make_unique<CalibreSource>(); }

} // namespace libros::formats
