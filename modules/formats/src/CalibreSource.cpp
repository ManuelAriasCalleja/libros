#include "CalibreSource.hpp"

#include "OpfParser.hpp"
#include "libros/Hash.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QFile>
#include <QHash>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUrl>
#include <QUuid>

#include <functional>
#include <stdexcept>

namespace libros::formats {

namespace {

const QString databaseName = QStringLiteral("metadata.db");
const QString opfName = QStringLiteral("metadata.opf");
constexpr qint64 maxOpf = 8 * 1024 * 1024;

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
        db.setDatabaseName(QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded) + QStringLiteral("?immutable=1"));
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

    void each(const char *sql, const std::function<void(const QSqlQuery &)> &row)
    {
        QSqlQuery query(QSqlDatabase::database(name_, false));
        query.setForwardOnly(true);
        if (!ok_ || !query.exec(QString::fromUtf8(sql)))
            throw std::runtime_error("no se puede leer la base de datos de Calibre");
        while (query.next())
            row(query);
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
    db.each("SELECT id, title, pubdate, series_index, path FROM books", [&](const QSqlQuery &q) {
        BookMetadata m;
        m.title = q.value(1).toString().simplified();
        m.date = normalizeDate(q.value(2).toString());
        m.seriesIndex = q.value(3).toDouble();
        books.insert(q.value(0).toLongLong(), m);
        paths.insert(q.value(0).toLongLong(), q.value(4).toString());
    });
    const auto with = [&](const QSqlQuery &q, const std::function<void(BookMetadata &)> &action) {
        if (const auto it = books.find(q.value(0).toLongLong()); it != books.end())
            action(*it);
    };
    db.each("SELECT l.book, a.name, a.sort FROM books_authors_link l JOIN authors a ON a.id = l.author ORDER BY l.id",
        [&](const QSqlQuery &q) {
            with(q, [&](BookMetadata &m) {
                // Calibre guarda las comas de los nombres como barras.
                m.contributors.append({ q.value(1).toString().replace(QLatin1Char('|'), QLatin1Char(',')),
                    q.value(2).toString().replace(QLatin1Char('|'), QLatin1Char(',')), Role::Author });
            });
        });
    db.each("SELECT l.book, s.name FROM books_series_link l JOIN series s ON s.id = l.series",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.series = q.value(1).toString(); }); });
    db.each("SELECT l.book, t.name FROM books_tags_link l JOIN tags t ON t.id = l.tag ORDER BY l.id",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.tags << q.value(1).toString(); }); });
    db.each("SELECT l.book, p.name FROM books_publishers_link l JOIN publishers p ON p.id = l.publisher",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.publisher = q.value(1).toString(); }); });
    db.each("SELECT l.book, g.lang_code FROM books_languages_link l JOIN languages g ON g.id = l.lang_code "
            "ORDER BY l.item_order",
        [&](const QSqlQuery &q) {
            with(q, [&](BookMetadata &m) {
                if (m.language.isEmpty())
                    m.language = normalizeLanguage(q.value(1).toString());
            });
        });
    db.each("SELECT book, text FROM comments",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.description = stripHtml(q.value(1).toString()); }); });
    db.each("SELECT book, val FROM identifiers WHERE type = 'isbn'",
        [&](const QSqlQuery &q) { with(q, [&](BookMetadata &m) { m.isbn = normalizeIsbn(q.value(1).toString()); }); });
    db.each("SELECT l.book, r.rating FROM books_ratings_link l JOIN ratings r ON r.id = l.rating WHERE r.rating > 0",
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
                try {
                    library_.insert(readLibrary(root_ + QLatin1Char('/') + entry.path, folderOf(entry.path)));
                } catch (const std::exception &) {
                    unreadable_ << entry.path;
                }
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
    }

    quint64 signature(const QString &bookPath) const override
    {
        if (const auto it = library_.constFind(pathKey(bookPath)); it != library_.constEnd())
            return it->signature;
        const Opf *opf = opfFor(bookPath);
        return opf ? opf->signature : 0;
    }

    std::optional<BookMetadata> metadata(const QString &bookPath) const override
    {
        // La base de datos manda sobre el OPF, que es una copia que Calibre hace de ella.
        if (const auto it = library_.constFind(pathKey(bookPath)); it != library_.constEnd())
            return it->metadata;
        const Opf *opf = opfFor(bookPath);
        if (!opf || opf->size > maxOpf)
            return std::nullopt;
        QFile file(root_ + QLatin1Char('/') + opf->path);
        if (!file.open(QIODevice::ReadOnly))
            return std::nullopt;
        BookMetadata m = parseOpf(file.readAll()).metadata;
        m.coverPath.clear(); // se refiere a un fichero de la carpeta, no a uno de dentro del libro
        if (m.title.isEmpty())
            return std::nullopt;
        // En una carpeta con varios libros, el metadata.opf solo vale para el que se llame así.
        const QString folder = pathKey(folderOf(bookPath));
        if (pathKey(opf->path) == folder + opfName && shared_.contains(folder)) {
            const QString title = fold(m.title);
            const QString stem = fold(stemOf(bookPath));
            if (!stem.contains(title) && !title.contains(stem))
                return std::nullopt;
        }
        return m;
    }

    QStringList unreadable() const override { return unreadable_; }

private:
    struct Opf {
        QString path;
        quint64 signature;
        qint64 size;
    };

    // «Libro.opf» al lado de «Libro.epub», o el metadata.opf de la carpeta.
    const Opf *opfFor(const QString &bookPath) const
    {
        const QString folder = folderOf(bookPath);
        auto it = opfs_.constFind(pathKey(folder + stemOf(bookPath) + QStringLiteral(".opf")));
        if (it == opfs_.constEnd())
            it = opfs_.constFind(pathKey(folder) + opfName);
        return it == opfs_.constEnd() ? nullptr : &*it;
    }

    QString root_;
    QHash<QString, Known> library_;
    QHash<QString, Opf> opfs_;
    QSet<QString> shared_;
    QStringList unreadable_;
};

class CalibreSource : public MetadataSource {
public:
    QString id() const override { return QStringLiteral("calibre"); }

    bool isSidecar(const QString &fileName) const override
    {
        return fileName.compare(databaseName, Qt::CaseInsensitive) == 0
            || fileName.endsWith(QLatin1String(".opf"), Qt::CaseInsensitive);
    }

    QString coverFileName() const override { return QStringLiteral("cover.jpg"); }

    std::unique_ptr<ExternalMetadata> open(const QString &root, const WalkResult &walk) const override
    {
        return std::make_unique<CalibreMetadata>(root, walk);
    }
};

} // namespace

std::unique_ptr<MetadataSource> makeCalibreSource() { return std::make_unique<CalibreSource>(); }

} // namespace libros::formats
