// Metadatos de Calibre (metadata.db y metadata.opf), comprimidos y documentos.

#include "EpubBuilder.hpp"
#include "RarIndex.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/formats/Formats.hpp"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

using namespace libros;
using namespace libros::test;

namespace {

struct Fixture {
    QTemporaryDir dir;
    ReaderRegistry readers;
    std::unique_ptr<Store> store;
    Collection collection;

    Fixture()
    {
        formats::registerAllFormats(readers);
        QDir(dir.path()).mkpath(QStringLiteral("a"));
        store = Store::open(dir.filePath(QStringLiteral("datos/c.sqlite")));
        collection = store->addCollection(QStringLiteral("Colección"), dir.filePath(QStringLiteral("a")));
    }

    QString path(const QString &relative) const { return dir.filePath(QStringLiteral("a/") + relative); }

    void write(const QString &relative, const QByteArray &data) const
    {
        QDir().mkpath(QFileInfo(path(relative)).absolutePath());
        QFile f(path(relative));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }

    ScanSummary scan() { return Scanner(*store, readers).scan(collection.id); }

    std::optional<BookView> bookAt(const QString &relative)
    {
        const QVariant id = store->scalar(
            QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE f.ruta = ?"),
            { relative });
        return id.isValid() ? store->book(id.toLongLong()) : std::nullopt;
    }

    qint64 found(const QString &text) { return search(*store, { text }).total; }

    QStringList everything() const
    {
        QStringList out;
        QDirIterator it(dir.filePath(QStringLiteral("a")), QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot,
            QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            out << QStringLiteral("%1 %2 %3").arg(it.filePath()).arg(it.fileInfo().size()).arg(
                it.fileInfo().lastModified().toMSecsSinceEpoch());
        }
        out.sort();
        return out;
    }
};

// Una biblioteca de Calibre con lo que se lee de ella.
class CalibreLibrary {
public:
    explicit CalibreLibrary(const QString &path)
    {
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("biblioteca"));
        db.setDatabaseName(path);
        QVERIFY(db.open());
        for (const char *sql : {
                 "CREATE TABLE books (id INTEGER PRIMARY KEY, title TEXT, pubdate TEXT, series_index REAL, path TEXT)",
                 "CREATE TABLE data (id INTEGER PRIMARY KEY, book INTEGER, format TEXT, name TEXT)",
                 "CREATE TABLE authors (id INTEGER PRIMARY KEY, name TEXT, sort TEXT)",
                 "CREATE TABLE books_authors_link (id INTEGER PRIMARY KEY, book INTEGER, author INTEGER)",
                 "CREATE TABLE series (id INTEGER PRIMARY KEY, name TEXT)",
                 "CREATE TABLE books_series_link (id INTEGER PRIMARY KEY, book INTEGER, series INTEGER)",
                 "CREATE TABLE tags (id INTEGER PRIMARY KEY, name TEXT)",
                 "CREATE TABLE books_tags_link (id INTEGER PRIMARY KEY, book INTEGER, tag INTEGER)",
                 "CREATE TABLE publishers (id INTEGER PRIMARY KEY, name TEXT)",
                 "CREATE TABLE books_publishers_link (id INTEGER PRIMARY KEY, book INTEGER, publisher INTEGER)",
                 "CREATE TABLE languages (id INTEGER PRIMARY KEY, lang_code TEXT)",
                 "CREATE TABLE books_languages_link (id INTEGER PRIMARY KEY, book INTEGER, lang_code INTEGER, "
                 "item_order INTEGER)",
                 "CREATE TABLE comments (id INTEGER PRIMARY KEY, book INTEGER, text TEXT)",
                 "CREATE TABLE identifiers (id INTEGER PRIMARY KEY, book INTEGER, type TEXT, val TEXT)",
                 "CREATE TABLE ratings (id INTEGER PRIMARY KEY, rating INTEGER)",
                 "CREATE TABLE books_ratings_link (id INTEGER PRIMARY KEY, book INTEGER, rating INTEGER)",
                 "INSERT INTO languages VALUES (1, 'spa')",
                 "INSERT INTO ratings VALUES (1, 8)",
             })
            exec(QString::fromLatin1(sql));
    }

    ~CalibreLibrary()
    {
        {
            QSqlDatabase db = QSqlDatabase::database(QStringLiteral("biblioteca"));
            db.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("biblioteca"));
    }

    void exec(const QString &sql, const QVariantList &values = {})
    {
        QSqlQuery query(QSqlDatabase::database(QStringLiteral("biblioteca")));
        QVERIFY2(query.prepare(sql), qPrintable(query.lastError().text()));
        for (const QVariant &v : values)
            query.addBindValue(v);
        QVERIFY2(query.exec(), qPrintable(query.lastError().text()));
    }

    void add(int id, const QString &title, const QString &author, const QString &folder, const QString &name,
        const QString &format)
    {
        exec(QStringLiteral("INSERT INTO books VALUES (?, ?, '0101-01-01 00:00:00+00:00', 3.0, ?)"), { id, title, folder });
        exec(QStringLiteral("INSERT INTO authors VALUES (?, ?, ?)"), { id, author, QString() });
        exec(QStringLiteral("INSERT INTO books_authors_link VALUES (?, ?, ?)"), { id, id, id });
        exec(QStringLiteral("INSERT INTO data (book, format, name) VALUES (?, ?, ?)"), { id, format, name });
        exec(QStringLiteral("INSERT INTO books_languages_link VALUES (?, ?, 1, 0)"), { id, id });
    }
};

QByteArray opf(const QString &title, const QString &author, const QByteArray &more = {})
{
    return "<?xml version='1.0'?><package xmlns='http://www.idpf.org/2007/opf' version='2.0'>"
           "<metadata xmlns:dc='http://purl.org/dc/elements/1.1/'><dc:title>"
        + title.toUtf8() + "</dc:title><dc:creator>" + author.toUtf8() + "</dc:creator>" + more
        + "</metadata></package>";
}

void put16(QByteArray &out, quint32 v)
{
    const quint16 le = qToLittleEndian(quint16(v));
    out.append(reinterpret_cast<const char *>(&le), 2);
}

void put32(QByteArray &out, quint32 v)
{
    const quint32 le = qToLittleEndian(v);
    out.append(reinterpret_cast<const char *>(&le), 4);
}

QByteArray rar4(const QList<QByteArray> &names)
{
    QByteArray out("Rar!\x1A\x07\x00", 7);
    const auto block = [&](uchar type, quint32 flags, const QByteArray &body, const QByteArray &data = {}) {
        put16(out, 0);
        out.append(char(type));
        put16(out, flags);
        put16(out, quint32(7 + body.size()));
        out += body + data;
    };
    block(0x73, 0, QByteArray(6, '\0'));
    for (const QByteArray &name : names) {
        QByteArray body;
        put32(body, 5); // tamaño comprimido
        put32(body, 5);
        body += QByteArray(1, '\0');
        put32(body, 0);
        put32(body, 0);
        body += QByteArray(2, '\0');
        put16(body, quint32(name.size()));
        put32(body, 0);
        body += name;
        block(0x74, 0x8000, body, "hola!");
    }
    block(0x7B, 0, {});
    return out;
}

QByteArray rar5(const QList<QByteArray> &names)
{
    QByteArray out("Rar!\x1A\x07\x01\x00", 8);
    const auto block = [&](const QByteArray &body, const QByteArray &data = {}) {
        put32(out, 0);
        out.append(char(body.size()));
        out += body + data;
    };
    block(QByteArray("\x01\x00\x00", 3));
    for (const QByteArray &name : names) {
        QByteArray body("\x02\x02\x05", 3); // fichero, con datos, cinco octetos
        body += QByteArray("\x00\x05\x00\x00\x00", 5);
        body.append(char(name.size()));
        body += name;
        block(body, "hola!");
    }
    block(QByteArray("\x05\x00\x00", 3));
    return out;
}

QStringList rarNames(QByteArray data)
{
    QBuffer buffer(&data);
    buffer.open(QIODevice::ReadOnly);
    return formats::readRarIndex(buffer, 100).names;
}

} // namespace

class TestCalibre : public QObject {
    Q_OBJECT

private slots:
    void databaseWinsOverTheFile()
    {
        Fixture f;
        f.write(QStringLiteral("Lib/Julio Ferrán/Niebla (7)/Niebla - Julio Ferrán.epub"),
            simpleEpub(QStringLiteral("niebla_v1"), QStringLiteral("index")));
        f.write(QStringLiteral("Lib/Julio Ferrán/Niebla (7)/Niebla - Julio Ferrán.mobi"),
            QByteArray(60, '\0') + "BOOKMOBI");
        {
            CalibreLibrary lib(f.path(QStringLiteral("Lib/metadata.db")));
            const QString folder = QStringLiteral("Julio Ferrán/Niebla (7)");
            lib.add(7, QStringLiteral("Niebla azul"), QStringLiteral("Ferrán| Julio"), folder,
                QStringLiteral("Niebla - Julio Ferrán"), QStringLiteral("EPUB"));
            lib.exec(QStringLiteral("INSERT INTO data (book, format, name) VALUES (7, 'MOBI', 'Niebla - Julio Ferrán')"));
            lib.exec(QStringLiteral("INSERT INTO series VALUES (1, 'Faros')"));
            lib.exec(QStringLiteral("INSERT INTO books_series_link VALUES (1, 7, 1)"));
            lib.exec(QStringLiteral("INSERT INTO comments VALUES (1, 7, '<p>Un faro &amp; un barco.</p>')"));
            lib.exec(QStringLiteral("INSERT INTO identifiers VALUES (1, 7, 'isbn', '9780306406157')"));
            lib.exec(QStringLiteral("INSERT INTO tags VALUES (1, 'Náutica')"));
            lib.exec(QStringLiteral("INSERT INTO books_tags_link VALUES (1, 7, 1)"));
            lib.exec(QStringLiteral("INSERT INTO books_ratings_link VALUES (1, 7, 1)"));
        }
        const QStringList before = f.everything();
        QCOMPARE(f.scan().added, 2);
        QCOMPARE(f.everything(), before); // ni un metadata.db-wal (E-11)

        for (const char *extension : { "epub", "mobi" }) {
            const auto book = f.bookAt(
                QStringLiteral("Lib/Julio Ferrán/Niebla (7)/Niebla - Julio Ferrán.%1").arg(QLatin1String(extension)));
            QVERIFY(book.has_value());
            QCOMPARE(book->title, QStringLiteral("Niebla azul"));
            QCOMPARE(book->authors, QStringList { QStringLiteral("Julio Ferrán") });
            QCOMPARE(book->series, QStringLiteral("Faros"));
            QCOMPARE(book->seriesIndex, std::optional(3.0));
            QCOMPARE(book->description, QStringLiteral("Un faro & un barco."));
            QCOMPARE(book->isbn, QStringLiteral("9780306406157"));
            QCOMPARE(book->tags, QStringList { QStringLiteral("Náutica") });
            QCOMPARE(book->language, QStringLiteral("es"));
            QCOMPARE(book->date, QString()); // 0101-01-01 es que no se sabe
            QCOMPARE(book->rating, std::optional(8));
            QVERIFY(!book->incomplete);
        }
        // Lo que decía el fichero se conserva aparte.
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT valor FROM metadato_extraido WHERE fuente = 'fichero' "
                                                "AND campo = 'titulo'")).toString(),
            QStringLiteral("niebla_v1"));
        QCOMPARE(f.found(QStringLiteral("nautica")), 2);
    }

    void changesInTheDatabaseAreNoticed()
    {
        Fixture f;
        f.write(QStringLiteral("A/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.write(QStringLiteral("A/dos.epub"), simpleEpub(QStringLiteral("Dos"), QStringLiteral("Ana")));
        CalibreLibrary lib(f.path(QStringLiteral("metadata.db")));
        lib.add(1, QStringLiteral("Uno C"), QStringLiteral("Ana"), QStringLiteral("A"), QStringLiteral("uno"),
            QStringLiteral("EPUB"));
        lib.add(2, QStringLiteral("Dos C"), QStringLiteral("Ana"), QStringLiteral("A"), QStringLiteral("dos"),
            QStringLiteral("EPUB"));
        f.scan();
        QCOMPARE(f.scan().updated, 0);
        lib.exec(QStringLiteral("UPDATE books SET title = 'Uno corregido' WHERE id = 1"));
        QCOMPARE(f.scan().updated, 1); // solo el que ha cambiado
        QCOMPARE(f.bookAt(QStringLiteral("A/uno.epub"))->title, QStringLiteral("Uno corregido"));
        // Y si deja de estar en la biblioteca, vuelve a lo que dice el fichero.
        lib.exec(QStringLiteral("DELETE FROM data WHERE book = 1"));
        QCOMPARE(f.scan().updated, 1);
        QCOMPARE(f.bookAt(QStringLiteral("A/uno.epub"))->title, QStringLiteral("Uno"));
    }

    // M-3: lo que corrige el usuario en el programa manda también sobre Calibre.
    void userCorrectionsWinOverCalibre()
    {
        Fixture f;
        f.write(QStringLiteral("A/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.write(QStringLiteral("A/metadata.opf"), opf(QStringLiteral("Uno OPF"), QStringLiteral("Ana")));
        f.scan();
        const qint64 id = f.bookAt(QStringLiteral("A/uno.epub"))->workId;
        f.store->scalar(QStringLiteral("UPDATE obra SET titulo = 'Mío'"));
        f.store->scalar(QStringLiteral("INSERT INTO correccion (obra, campo) VALUES (?, 'titulo')"), { id });
        f.write(QStringLiteral("A/metadata.opf"), opf(QStringLiteral("Uno OPF nuevo"), QStringLiteral("Ana")));
        QCOMPARE(f.scan().updated, 1);
        QCOMPARE(f.bookAt(QStringLiteral("A/uno.epub"))->title, QStringLiteral("Mío"));
    }

    void opfNextToTheBook()
    {
        Fixture f;
        f.write(QStringLiteral("A/B (1)/b.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("A/B (1)/metadata.opf"),
            opf(QStringLiteral("Título del OPF"), QStringLiteral("Eva Nadal"),
                "<meta name='calibre:series' content='Faros'/><meta name='calibre:rating' content='6.0'/>"));
        f.write(QStringLiteral("A/suelto.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("A/suelto.opf"), opf(QStringLiteral("Suelto"), QStringLiteral("Ana")));
        f.scan();
        const auto book = f.bookAt(QStringLiteral("A/B (1)/b.pdf"));
        QCOMPARE(book->title, QStringLiteral("Título del OPF"));
        QCOMPARE(book->series, QStringLiteral("Faros"));
        QCOMPARE(book->rating, std::optional(6));
        QVERIFY(!book->incomplete);
        QCOMPARE(f.bookAt(QStringLiteral("A/suelto.pdf"))->title, QStringLiteral("Suelto"));
    }

    void opfOfASharedFolderOnlyForItsBook()
    {
        Fixture f;
        f.write(QStringLiteral("A/Niebla azul - Eva Nadal.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("A/Otro libro.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("A/metadata.opf"), opf(QStringLiteral("Niebla azul"), QStringLiteral("Eva Nadal")));
        f.scan();
        QVERIFY(!f.bookAt(QStringLiteral("A/Niebla azul - Eva Nadal.pdf"))->incomplete);
        QCOMPARE(f.bookAt(QStringLiteral("A/Otro libro.pdf"))->title, QStringLiteral("Otro libro"));
    }

    // La portada del OPF de una carpeta compartida es solo de su libro; y si se queda solo, es el suyo.
    void sharedFolderSignatures()
    {
        Fixture f;
        f.write(QStringLiteral("A/Niebla.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("A/Otro faro.pdf"), "%PDF-1.4 b");
        f.write(QStringLiteral("A/metadata.opf"), opf(QStringLiteral("Niebla"), QStringLiteral("Eva Nadal")));
        f.write(QStringLiteral("A/cover.jpg"), "imagen");
        f.scan();
        const auto external = [&](const QString &path) {
            return f.store->scalar(QStringLiteral("SELECT firma_externa FROM fichero WHERE ruta = ?"), { path }).toLongLong();
        };
        QVERIFY(external(QStringLiteral("A/Niebla.pdf")) != 0);
        QCOMPARE(external(QStringLiteral("A/Otro faro.pdf")), 0);
        // Calibre cambia la portada: es otra cosa.
        const qint64 before = external(QStringLiteral("A/Niebla.pdf"));
        f.write(QStringLiteral("A/cover.jpg"), "otra imagen");
        f.scan();
        QVERIFY(external(QStringLiteral("A/Niebla.pdf")) != before);

        f.write(QStringLiteral("B/aaa.pdf"), "%PDF-1.4 c");
        f.write(QStringLiteral("B/bbb.pdf"), "%PDF-1.4 d");
        f.write(QStringLiteral("B/metadata.opf"), opf(QStringLiteral("Niebla azul"), QStringLiteral("Eva Nadal")));
        f.scan();
        QCOMPARE(external(QStringLiteral("B/aaa.pdf")), 0);
        QVERIFY(QFile::remove(f.path(QStringLiteral("B/bbb.pdf"))));
        f.scan();
        QCOMPARE(f.bookAt(QStringLiteral("B/aaa.pdf"))->title, QStringLiteral("Niebla azul"));
    }

    // Que no se pueda leer en un momento lo que dice Calibre no es que no diga nada.
    void calibreThatCannotBeReadForAMoment()
    {
        Fixture f;
        f.write(QStringLiteral("x/uno.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("x/metadata.opf"), opf(QStringLiteral("Título OPF"), QStringLiteral("Eva Nadal")));
        f.write(QStringLiteral("B/Niebla (1)/Niebla.pdf"), "%PDF-1.4 n");
        {
            CalibreLibrary library(f.path(QStringLiteral("B/metadata.db")));
            library.add(1, QStringLiteral("Niebla de Calibre"), QStringLiteral("Julio Ferrán"), QStringLiteral("Niebla (1)"), QStringLiteral("Niebla"), QStringLiteral("PDF"));
        }
        const auto lock = [&](bool on) {
            for (const char *name : { "x/metadata.opf", "B/metadata.db" })
                QFile::setPermissions(f.path(QString::fromLatin1(name)), on ? QFile::Permissions() : QFile::ReadOwner | QFile::WriteOwner);
        };
        lock(true);
        if (QFileInfo(f.path(QStringLiteral("x/metadata.opf"))).isReadable()) {
            lock(false);
            QSKIP("Aquí los permisos no impiden leer.");
        }
        f.scan(); // recién llegados, y todavía no se puede
        lock(false);
        f.scan();
        QCOMPARE(f.bookAt(QStringLiteral("x/uno.pdf"))->title, QStringLiteral("Título OPF"));
        QCOMPARE(f.bookAt(QStringLiteral("B/Niebla (1)/Niebla.pdf"))->title, QStringLiteral("Niebla de Calibre"));
        // Ya catalogados, deja de poderse un rato: se queda lo que se sabía.
        lock(true);
        f.scan();
        QCOMPARE(f.bookAt(QStringLiteral("x/uno.pdf"))->title, QStringLiteral("Título OPF"));
        QCOMPARE(f.bookAt(QStringLiteral("B/Niebla (1)/Niebla.pdf"))->title, QStringLiteral("Niebla de Calibre"));
        lock(false);
        f.scan();
        QCOMPARE(f.bookAt(QStringLiteral("B/Niebla (1)/Niebla.pdf"))->title, QStringLiteral("Niebla de Calibre"));
    }

    // Bases de datos raras: una etiqueta nula, tablas que faltan, o una vista que no se acaba nunca.
    void strangeDatabases()
    {
        Fixture f;
        f.write(QStringLiteral("A/Niebla (1)/Niebla.pdf"), "%PDF-1.4 a");
        f.write(QStringLiteral("B/Faro (1)/Faro.pdf"), "%PDF-1.4 b");
        f.write(QStringLiteral("C/Mar (1)/Mar.pdf"), "%PDF-1.4 c");
        {
            CalibreLibrary library(f.path(QStringLiteral("A/metadata.db")));
            library.add(1, QStringLiteral("Niebla azul"), QStringLiteral("Eva Nadal"), QStringLiteral("Niebla (1)"), QStringLiteral("Niebla"), QStringLiteral("PDF"));
            library.exec(QStringLiteral("INSERT INTO tags VALUES (1, NULL)"));
            library.exec(QStringLiteral("INSERT INTO books_tags_link VALUES (1, 1, 1)"));
        }
        {
            CalibreLibrary library(f.path(QStringLiteral("B/metadata.db")));
            library.add(1, QStringLiteral("El faro"), QStringLiteral("Eva Nadal"), QStringLiteral("Faro (1)"), QStringLiteral("Faro"), QStringLiteral("PDF"));
            for (const char *table : { "identifiers", "books_languages_link", "ratings" })
                library.exec(QStringLiteral("DROP TABLE %1").arg(QLatin1String(table)));
        }
        {
            CalibreLibrary library(f.path(QStringLiteral("C/metadata.db")));
            library.exec(QStringLiteral("DROP TABLE books"));
            library.exec(QStringLiteral("CREATE VIEW books AS WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n) "
                                        "SELECT i AS id, 'x' AS title, '' AS pubdate, 1.0 AS series_index, '' AS path FROM n WHERE i < 0"));
        }
        f.scan();
        QCOMPARE(f.bookAt(QStringLiteral("A/Niebla (1)/Niebla.pdf"))->title, QStringLiteral("Niebla azul"));
        QCOMPARE(f.bookAt(QStringLiteral("B/Faro (1)/Faro.pdf"))->title, QStringLiteral("El faro"));
        QCOMPARE(f.bookAt(QStringLiteral("C/Mar (1)/Mar.pdf"))->title, QStringLiteral("Mar"));
    }

    void placeholdersDoNotHideRealData()
    {
        Fixture f;
        f.write(QStringLiteral("A/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana Pérez")));
        f.write(QStringLiteral("A/metadata.opf"), opf(QStringLiteral("Unknown"), QStringLiteral("Desconocido")));
        f.scan();
        const auto book = f.bookAt(QStringLiteral("A/uno.epub"));
        QCOMPARE(book->title, QStringLiteral("Uno"));
        QCOMPARE(book->authors, QStringList { QStringLiteral("Ana Pérez") });
    }

    void damagedBookIsStillKnownByCalibre()
    {
        Fixture f;
        f.write(QStringLiteral("A/uno.epub"), "PK\x03\x04roto");
        f.write(QStringLiteral("A/metadata.opf"), opf(QStringLiteral("Niebla azul"), QStringLiteral("Eva Nadal")));
        QCOMPARE(f.scan().unreadable, 1);
        QCOMPARE(f.bookAt(QStringLiteral("A/uno.epub"))->title, QStringLiteral("Niebla azul"));
    }

    void badDatabaseDoesNotStopTheScan_data()
    {
        QTest::addColumn<QByteArray>("data");
        QTest::newRow("basura") << QByteArray(5000, 'z');
        QTest::newRow("vacía") << QByteArray();
        QTest::newRow("sin tablas") << QByteArray("SQLite format 3\0", 16) + QByteArray(4096, '\0');
    }

    void badDatabaseDoesNotStopTheScan()
    {
        QFETCH(QByteArray, data);
        Fixture f;
        f.write(QStringLiteral("metadata.db"), data);
        f.write(QStringLiteral("uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        const QStringList before = f.everything();
        f.scan();
        QCOMPARE(f.everything(), before);
        QCOMPARE(f.bookAt(QStringLiteral("uno.epub"))->title, QStringLiteral("Uno"));
        QCOMPARE(f.store->issues().size(), 1);
    }

    void movedIntoALibraryTakesItsMetadata()
    {
        Fixture f;
        f.write(QStringLiteral("uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.scan();
        f.write(QStringLiteral("A/metadata.opf"), opf(QStringLiteral("Uno en Calibre"), QStringLiteral("Ana")));
        QVERIFY(QFile::rename(f.path(QStringLiteral("uno.epub")), f.path(QStringLiteral("A/uno.epub"))));
        QCOMPARE(f.scan().moved, 1);
        QCOMPARE(f.bookAt(QStringLiteral("A/uno.epub"))->title, QStringLiteral("Uno en Calibre"));
        QCOMPARE(f.scan().updated, 0);
    }

    void documentsAreCatalogued()
    {
        Fixture f;
        const QByteArray ole("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1 resto", 14);
        f.write(QStringLiteral("F/Ferrán, Julio - Uno.doc"), ole);
        f.write(QStringLiteral("F/Ferrán, Julio - Dos.doc"), "{\\rtf1 hola}"); // Word lo abre igual
        f.write(QStringLiteral("F/Ferrán, Julio - Tres [PDF].rtf"), "{\\rtf1 hola}");
        f.write(QStringLiteral("F/Ferrán, Julio - Cuatro.lit"), "ITOLITLS...");
        f.write(QStringLiteral("F/Ferrán, Julio - Cinco.htm"), "<html>hola</html>");
        f.write(QStringLiteral("F/Ferrán, Julio - Seis.txt"), "Érase una vez");
        f.write(QStringLiteral("F/Ferrán, Julio - Siete.djvu"), "AT&TFORM....");
        f.write(QStringLiteral("F/Ferrán, Julio - Ocho.cbr"),
            ZipBuilder().add(QStringLiteral("01.jpg"), "x").build());
        f.write(QStringLiteral("F/Ferrán, Julio - Nueve.docx"), "PK\x03\x04...");
        f.write(QStringLiteral("F/portada.jpg"), "no es un libro");
        const ScanSummary s = f.scan();
        QCOMPARE(s.added, 9);
        QCOMPARE(f.store->issues().size(), 0);
        QCOMPARE(f.found(QStringLiteral("ferran julio")), 9);
        QCOMPARE(f.bookAt(QStringLiteral("F/Ferrán, Julio - Tres [PDF].rtf"))->title, QStringLiteral("Tres"));
    }

    void zeroFilledFilesAreReported()
    {
        Fixture f;
        f.write(QStringLiteral("uno.txt"), QByteArray(5000, '\0'));
        f.write(QStringLiteral("dos.pdf"), QByteArray(5000, '\0'));
        f.write(QStringLiteral("tres.doc"), QByteArray(5000, '\0'));
        QCOMPARE(f.scan().unreadable, 3);
    }

    void contentsOfArchivesCanBeSearched()
    {
        Fixture f;
        f.write(QStringLiteral("F/Ferrán, Julio - Cuentos (doc).zip"),
            ZipBuilder()
                .add(QStringLiteral("Relatos/El farolero.doc"), "uno")
                .add(QStringLiteral("Relatos/La goleta.doc"), "dos")
                .add(QStringLiteral("Relatos/portada.jpg"), "no")
                .build());
        f.write(QStringLiteral("F/Nadal, Eva - Poemas.rar"), rar4({ "Nadal\\Albatros.doc", "Nadal\\foto.jpg" }));
        f.write(QStringLiteral("F/Nadal, Eva - Cartas.rar"), rar5({ "Nadal/Bitácora.pdf" }));
        f.write(QStringLiteral("F/Nadal, Eva - Discos.zip"),
            QByteArray("PK00") + ZipBuilder().add(QStringLiteral("a.doc"), "x").build());
        f.write(QStringLiteral("F/Nadal, Eva - Viejo.ace"), "0123456**ACE**...");
        QCOMPARE(f.scan().added, 5);
        QCOMPARE(f.store->issues().size(), 0);
        const auto book = f.bookAt(QStringLiteral("F/Ferrán, Julio - Cuentos (doc).zip"));
        QCOMPARE(book->title, QStringLiteral("Cuentos"));
        QCOMPARE(book->contents,
            (QStringList { QStringLiteral("Relatos"), QStringLiteral("El farolero"), QStringLiteral("La goleta") }));
        QCOMPARE(f.found(QStringLiteral("ferran goleta")), 1);
        QCOMPARE(f.found(QStringLiteral("albatros")), 1);
        QCOMPARE(f.found(QStringLiteral("bitacora")), 1);
        QCOMPARE(f.found(QStringLiteral("foto")), 0);
    }

    void brokenArchives()
    {
        Fixture f;
        f.write(QStringLiteral("uno.zip"), "PK\x03\x04" + QByteArray(300, 'x'));
        f.write(QStringLiteral("dos.rar"), QByteArray("Rar!\x1A\x07\x00", 7) + QByteArray(300, 'x'));
        f.write(QStringLiteral("tres.rar"), rar4({ "Uno.doc" }).left(40));
        QCOMPARE(f.scan().unreadable, 3);
    }

    void damagedRarIsSurvived()
    {
        QCOMPARE(rarNames(rar4({ "a.doc", "b.doc" })), (QStringList { QStringLiteral("a.doc"), QStringLiteral("b.doc") }));
        QCOMPARE(rarNames(rar5({ "a.doc", "b.doc" })), (QStringList { QStringLiteral("a.doc"), QStringLiteral("b.doc") }));
        quint32 seed = 99;
        for (const QByteArray &good : { rar4({ "a.doc", "b.doc", "c.doc" }), rar5({ "a.doc", "b.doc", "c.doc" }) }) {
            for (int i = 0; i < 5000; ++i) {
                QByteArray bad = good;
                for (int j = 0; j < 4; ++j) {
                    seed = seed * 1664525 + 1013904223;
                    bad[8 + qsizetype((seed >> 8) % quint32(bad.size() - 8))] = char(seed >> 24);
                }
                rarNames(bad);
            }
        }
    }

    void onlyTheFirstVolume()
    {
        Fixture f;
        f.write(QStringLiteral("Niebla.part1.rar"), rar4({ "a.doc" }));
        f.write(QStringLiteral("Niebla.part2.rar"), rar4({ "a.doc" }));
        f.write(QStringLiteral("Niebla.part10.rar"), rar4({ "a.doc" }));
        // De este falta el primero: no por eso deja de verse.
        f.write(QStringLiteral("Faros.part03.rar"), rar4({ "a.doc" }));
        f.write(QStringLiteral("Faros.part02.rar"), rar4({ "a.doc" }));
        QCOMPARE(f.scan().added, 2);
        QCOMPARE(f.bookAt(QStringLiteral("Niebla.part1.rar"))->title, QStringLiteral("Niebla"));
        QCOMPARE(f.bookAt(QStringLiteral("Faros.part02.rar"))->title, QStringLiteral("Faros"));
    }

    // La ayuda y los complementos de un programa no son libros; un epub, esté donde esté, sí.
    void programFoldersAndWebPages()
    {
        Fixture f;
        f.write(QStringLiteral("Programa/cosa.DLL"), "x");
        f.write(QStringLiteral("Programa/licencia.txt"), "x");
        f.write(QStringLiteral("Programa/ayuda/indice.html"), "<html>");
        f.write(QStringLiteral("Programa/complemento.zip"), ZipBuilder().add(QStringLiteral("a.py"), "x").build());
        f.write(QStringLiteral("Programa/manual.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("Guardada.htm"), "<html>");
        f.write(QStringLiteral("Guardada_archivos/trozo.htm"), "<html>");
        f.write(QStringLiteral("suelta.dll"), "x"); // en la raíz no significa nada
        f.write(QStringLiteral("cuento.txt"), "x");
        QCOMPARE(f.scan().added, 3);
        QVERIFY(f.bookAt(QStringLiteral("Programa/manual.pdf")).has_value());
        QVERIFY(f.bookAt(QStringLiteral("Guardada.htm")).has_value());
        QVERIFY(f.bookAt(QStringLiteral("cuento.txt")).has_value());
    }

    // Se busca en todo a la vez, y cada resultado dice dónde está.
    void resultsSayWhereTheBookIs()
    {
        Fixture f;
        f.write(QStringLiteral("Estante/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        QDir(f.dir.path()).mkpath(QStringLiteral("b"));
        const Collection other = f.store->addCollection(QStringLiteral("Otra"), f.dir.filePath(QStringLiteral("b")));
        QVERIFY(QFile::copy(f.path(QStringLiteral("Estante/uno.epub")), f.dir.filePath(QStringLiteral("b/copia.epub"))));
        f.scan();
        Scanner(*f.store, f.readers).scan(other.id);
        const SearchResult result = search(*f.store, { QStringLiteral("uno") });
        QStringList places;
        for (const SearchRow &row : result.rows)
            places << row.location;
        QCOMPARE(places, (QStringList { QStringLiteral("Colección/Estante"), QStringLiteral("Otra") }));
    }
};

QTEST_GUILESS_MAIN(TestCalibre)
#include "tst_calibre.moc"
