// La exportación, con libros de verdad catalogados; y que lo que dice un PDF se guarda como indicio.

#include "EpubBuilder.hpp"
#include "libros/Edit.hpp"
#include "libros/Errors.hpp"
#include "libros/Export.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/formats/Formats.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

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
        QDir(dir.path()).mkpath(QStringLiteral("a/sub"));
        QDir(dir.path()).mkpath(QStringLiteral("salida"));
        store = Store::open(dir.filePath(QStringLiteral("datos/c.sqlite")));
        collection = store->addCollection(QStringLiteral("Colección"), dir.filePath(QStringLiteral("a")));
    }

    void write(const QString &relative, const QByteArray &data) const
    {
        QFile f(dir.filePath(QStringLiteral("a/") + relative));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }
    void scan() { Scanner(*store, readers).scan(collection.id); }
    QList<qint64> all() { return searchIds(*store, {}); }
    QString out(const QString &name) const { return dir.filePath(QStringLiteral("salida/") + name); }
};

QByteArray contents(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool fails(Fixture &f, const QString &path)
{
    try {
        exportBooks(*f.store, f.all(), path, ExportFormat::Csv);
    } catch (const Error &) {
        return true;
    }
    return false;
}

// Como lo leería una hoja de cálculo.
QList<QStringList> parseCsv(const QString &text, QChar separator)
{
    QList<QStringList> rows;
    QStringList row;
    QString field;
    bool quoted = false;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar c = text[i];
        if (quoted) {
            if (c == QLatin1Char('"') && i + 1 < text.size() && text[i + 1] == QLatin1Char('"')) {
                field += c;
                ++i;
            } else if (c == QLatin1Char('"')) {
                quoted = false;
            } else {
                field += c;
            }
        } else if (c == QLatin1Char('"')) {
            quoted = true;
        } else if (c == separator) {
            row << field;
            field.clear();
        } else if (c == QLatin1Char('\n')) {
            row << field;
            rows << row;
            row.clear();
            field.clear();
        } else if (c != QLatin1Char('\r')) {
            field += c;
        }
    }
    return rows;
}

QByteArray pdf(const QByteArray &title, const QByteArray &author)
{
    QByteArray out("%PDF-1.4\n");
    const qsizetype at = out.size();
    out += "1 0 obj\n<< /Title (" + title + ") /Author (" + author + ") >>\nendobj\n";
    const qsizetype xref = out.size();
    out += "xref\n0 2\n0000000000 65535 f \n" + QByteArray::number(at).rightJustified(10, '0')
        + " 00000 n \ntrailer\n<< /Size 2 /Info 1 0 R >>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
    return out;
}

} // namespace

class TestExport : public QObject {
    Q_OBJECT

private slots:
    void csv()
    {
        Fixture f;
        f.write(QStringLiteral("uno.epub"), simpleEpub(QStringLiteral("El \"faro\"; rojo"), QStringLiteral("Julio Ferrán")));
        f.write(QStringLiteral("dos.epub"), simpleEpub(QStringLiteral("=1+2"), QStringLiteral("@Ana")));
        f.scan();
        for (const QChar separator : { QLatin1Char(';'), QLatin1Char(',') }) {
            const QString path = f.out(QStringLiteral("ñ.csv"));
            QCOMPARE(exportBooks(*f.store, f.all(), path, ExportFormat::Csv, separator), std::optional(2));
            const QByteArray data = contents(path);
            QVERIFY(data.startsWith("\xEF\xBB\xBF"));
            const QList<QStringList> rows = parseCsv(QString::fromUtf8(data.mid(3)), separator);
            QCOMPARE(rows.size(), 3);
            for (const QStringList &row : rows)
                QCOMPARE(row.size(), 14);
            QCOMPARE(rows[0][0], QStringLiteral("Título"));
            // Nada de lo que hay en los libros se ejecuta al abrir la hoja.
            QStringList titles { rows[1][0], rows[2][0] };
            titles.sort();
            QCOMPARE(titles, (QStringList { QStringLiteral("'=1+2"), QStringLiteral("El \"faro\"; rojo") }));
            QVERIFY(rows[1][1] == QLatin1String("'@Ana") || rows[2][1] == QLatin1String("'@Ana"));
            QVERIFY(rows[1][12].endsWith(QLatin1String(".epub")));
        }
    }

    void json()
    {
        Fixture f;
        f.write(QStringLiteral("uno.epub"), simpleEpub(QStringLiteral("El \"faro\"\n"), QStringLiteral("Julio Ferrán")));
        f.write(QStringLiteral("dos.epub"), simpleEpub(QStringLiteral("=1+2"), QStringLiteral("Ana")));
        f.scan();
        const QString path = f.out(QStringLiteral("libros.json"));
        QCOMPARE(exportBooks(*f.store, f.all(), path, ExportFormat::Json), std::optional(2));
        QJsonParseError error;
        const QJsonArray books = QJsonDocument::fromJson(contents(path), &error).array();
        QCOMPARE(error.error, QJsonParseError::NoError);
        QCOMPARE(books.size(), 2);
        QStringList titles;
        for (const QJsonValue &b : books) {
            titles << b.toObject()[QStringLiteral("titulo")].toString();
            QCOMPARE(b.toObject()[QStringLiteral("ficheros")].toArray().size(), 1);
        }
        titles.sort();
        QCOMPARE(titles, (QStringList { QStringLiteral("=1+2"), QStringLiteral("El \"faro\"") }));
        // Sin ningún libro, también es un JSON válido.
        QCOMPARE(exportBooks(*f.store, {}, path, ExportFormat::Json), std::optional(0));
        QVERIFY(QJsonDocument::fromJson(contents(path)).isArray());
    }

    void orderIsKept()
    {
        Fixture f;
        for (const char *t : { "A", "B", "C" })
            f.write(QLatin1String(t) + QStringLiteral(".epub"), simpleEpub(QLatin1String(t), QStringLiteral("Ana")));
        f.scan();
        QList<qint64> ids = f.all();
        std::reverse(ids.begin(), ids.end());
        ids.insert(1, 999999); // ya no está: se salta
        QCOMPARE(exportBooks(*f.store, ids, f.out(QStringLiteral("x.csv")), ExportFormat::Csv), std::optional(3));
        const QList<QStringList> rows = parseCsv(QString::fromUtf8(contents(f.out(QStringLiteral("x.csv"))).mid(3)), QLatin1Char(';'));
        QCOMPARE(rows[1][0] + rows[2][0] + rows[3][0], QStringLiteral("CBA"));
    }

    // Las carpetas de libros no se tocan nunca.
    void collectionsAndTheCatalogAreProtected()
    {
        Fixture f;
        f.write(QStringLiteral("uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.scan();
        const QByteArray before = contents(f.dir.filePath(QStringLiteral("a/uno.epub")));
        QVERIFY(fails(f, f.dir.filePath(QStringLiteral("a/uno.epub"))));
        QVERIFY(fails(f, f.dir.filePath(QStringLiteral("a/lista.csv"))));
        QVERIFY(fails(f, f.dir.filePath(QStringLiteral("a/sub/lista.csv"))));
        QVERIFY(fails(f, f.dir.filePath(QStringLiteral("salida/../a/lista.csv"))));
        QVERIFY(fails(f, f.store->path()));
        QVERIFY(fails(f, f.dir.filePath(QStringLiteral("no/existe/lista.csv"))));
#ifdef Q_OS_UNIX
        QVERIFY(QFile::link(f.dir.filePath(QStringLiteral("a")), f.dir.filePath(QStringLiteral("enlace"))));
        QVERIFY(fails(f, f.dir.filePath(QStringLiteral("enlace/lista.csv"))));
        // Un enlace con otro nombre a un libro tampoco sirve para pisarlo.
        QVERIFY(QFile::link(f.dir.filePath(QStringLiteral("a/uno.epub")), f.out(QStringLiteral("trampa.csv"))));
        QVERIFY(fails(f, f.out(QStringLiteral("trampa.csv"))));
        // Ni un enlace a algo que todavía no existe, ni uno que no acaba.
        QVERIFY(QFile::link(f.dir.filePath(QStringLiteral("a/nuevo.csv")), f.out(QStringLiteral("colgante.csv"))));
        QVERIFY(fails(f, f.out(QStringLiteral("colgante.csv"))));
        QVERIFY(QFile::link(f.out(QStringLiteral("bucle.csv")), f.out(QStringLiteral("bucle.csv"))));
        QVERIFY(fails(f, f.out(QStringLiteral("bucle.csv"))));
        // Ni el catálogo, por un enlace que no se ve.
        QCOMPARE(::link(QFile::encodeName(f.store->path()).constData(), QFile::encodeName(f.out(QStringLiteral("duro.csv"))).constData()), 0);
        QVERIFY(fails(f, f.out(QStringLiteral("duro.csv"))));
#endif
        QCOMPARE(contents(f.dir.filePath(QStringLiteral("a/uno.epub"))), before);
        QCOMPARE(QDir(f.dir.filePath(QStringLiteral("a"))).entryList(QDir::Files).size(), 1);
        // Una carpeta que solo empieza igual no es la colección.
        QDir(f.dir.path()).mkpath(QStringLiteral("abc"));
        QVERIFY(!fails(f, f.dir.filePath(QStringLiteral("abc/lista.csv"))));
    }

    // Los números, con todas sus cifras; y ninguna letra de control.
    void numbersAndControlCharacters()
    {
        Fixture f;
        f.write(QStringLiteral("uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.scan();
        for (const double number : { 1234567.0, 2.5, 1000000.0, 0.125 }) {
            BookEdit edit;
            edit.seriesIndex = std::optional(number);
            edit.series = QStringLiteral("Faros");
            edit.title = QStringLiteral("a\x1B[31mb");
            f.store->editBooks(f.all(), edit);
            const QString path = f.out(QStringLiteral("n.csv"));
            exportBooks(*f.store, f.all(), path, ExportFormat::Csv, QLatin1Char(';'));
            const QList<QStringList> rows = parseCsv(QString::fromUtf8(contents(path).mid(3)), QLatin1Char(';'));
            QCOMPARE(QString(rows[1][3]).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(), number);
            QVERIFY(!rows[1][3].contains(QLatin1Char('e')));
            QVERIFY(!contents(path).contains('\x1B'));
        }
    }

    // Si se cancela, lo que hubiera sigue como estaba.
    void cancellingKeepsTheOldFile()
    {
        Fixture f;
        f.write(QStringLiteral("uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.scan();
        QFile old(f.out(QStringLiteral("x.csv")));
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.write("lo de antes");
        old.close();
        const std::atomic<bool> cancel { true };
        QCOMPARE(exportBooks(*f.store, f.all(), old.fileName(), ExportFormat::Csv, QLatin1Char(';'), &cancel), std::nullopt);
        QCOMPARE(contents(old.fileName()), QByteArray("lo de antes"));
        QCOMPARE(QDir(f.dir.filePath(QStringLiteral("salida"))).entryList(QDir::Files).size(), 1);
    }

    // Lo que dice un PDF sigue siendo un indicio después de guardarlo y volver a resolverlo.
    void pdfHintsSurviveInTheCatalog()
    {
        Fixture f;
        f.write(QStringLiteral("Ferran, Julio - Cancion.pdf"), pdf("Canci\\363n", "Julio Ferr\\341n"));
        f.write(QStringLiteral("Nadal, Eva - Niebla.pdf"), pdf("Microsoft Word - x.doc", "Administrador"));
        f.scan();
        const auto titles = [&] {
            QStringList out;
            for (const qint64 id : f.all()) {
                const BookView b = *f.store->book(id);
                out << b.title + QLatin1Char('/') + b.authors.join(QLatin1Char('&'))
                        + (b.incomplete ? QStringLiteral("?") : QString());
            }
            out.sort();
            return out;
        };
        const QStringList expected { QStringLiteral("Canción/Julio Ferrán"), QStringLiteral("Niebla/Eva Nadal?") };
        QCOMPARE(titles(), expected);
        for (const qint64 id : f.all()) {
            BookEdit edit;
            edit.title = QStringLiteral("Otro");
            f.store->editBooks({ id }, edit);
            f.store->resetBooks({ id });
        }
        QCOMPARE(titles(), expected);
        while (f.store->undo()) { }
        QCOMPARE(titles(), expected);
    }
};

QTEST_GUILESS_MAIN(TestExport)
#include "tst_export.moc"
