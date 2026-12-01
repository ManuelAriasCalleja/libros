// El almacén: abrir, migrar, colecciones, libros, correcciones y búsqueda.

#include "TimeLimit.hpp"
#include "libros/Errors.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

using namespace libros;
using namespace libros::test;

namespace {

struct Fixture {
    QTemporaryDir dir;
    std::unique_ptr<Store> store;
    Collection collection;

    Fixture()
    {
        QDir(dir.path()).mkpath(QStringLiteral("libros"));
        store = Store::open(dir.filePath(QStringLiteral("datos/catalogo.sqlite")));
        collection = store->addCollection(QStringLiteral("Mis libros"), dir.filePath(QStringLiteral("libros")));
    }
};

FileData file(const QString &path, quint64 hash = 1)
{
    FileData f;
    f.path = path;
    f.format = QStringLiteral("epub");
    f.size = 1000;
    f.mtimeMs = 5;
    f.quickHash = hash;
    f.readerVersion = 1;
    return f;
}

ResolvedBook book(const QString &title, const QString &author, const QString &series = {})
{
    ResolvedBook b;
    b.title = title;
    b.series = series;
    b.extracted.title = title;
    b.extracted.language = QStringLiteral("es");
    b.extracted.publisher = QStringLiteral("Editorial Inventada");
    b.extracted.tags = { QStringLiteral("Novela") };
    if (!author.isEmpty()) {
        b.extracted.contributors.append({ author, {}, Role::Author });
        b.people.append({ parseAuthor(author), Role::Author });
    }
    b.current = b.extracted;
    return b;
}

QStringList titles(Store &store, const QString &text, SortOrder order = SortOrder::Title)
{
    SearchQuery q;
    q.text = text;
    q.order = order;
    QStringList out;
    const SearchResult result = search(store, q);
    for (const SearchRow &row : result.rows)
        out << row.title;
    return out;
}

} // namespace

class TestStore : public QObject {
    Q_OBJECT

private slots:
    // Con el catálogo estropeado o el disco fallando, leer a medias no es haberlo leído todo.
    void aReadThatFailsHalfwayIsAnError()
    {
        QTemporaryDir dir;
        const QString good = dir.filePath(QStringLiteral("bueno.sqlite"));
        constexpr int rows = 400;
        qint64 collection = 0;
        {
            QDir(dir.path()).mkpath(QStringLiteral("libros"));
            const auto store = Store::open(good);
            collection = store->addCollection(QStringLiteral("P"), dir.filePath(QStringLiteral("libros"))).id;
            Store::Transaction transaction(*store);
            for (int i = 0; i < rows; ++i)
                store->insertBook(collection, file(QStringLiteral("carpeta/un nombre que ocupa lo suyo %1.epub").arg(i), quint64(i)),
                    book(QStringLiteral("Título %1").arg(i), QStringLiteral("Eva Nadal")));
            transaction.commit();
        }
        QFile in(good);
        QVERIFY(in.open(QIODevice::ReadOnly));
        const QByteArray data = in.readAll();
        constexpr qsizetype page = 4096;
        int complaints = 0;
        // La primera página es la del esquema: sin ella ni se abre.
        for (qsizetype at = page; at < data.size(); at += page) {
            const QString path = dir.filePath(QStringLiteral("malo%1.sqlite").arg(at));
            QByteArray broken = data;
            broken.replace(at, page, QByteArray(page, 'z'));
            QFile out(path);
            QVERIFY(out.open(QIODevice::WriteOnly));
            out.write(broken);
            out.close();
            try {
                const auto store = Store::open(path);
                QCOMPARE(store->knownFiles(collection).size(), rows);
            } catch (const Error &) {
                ++complaints;
            }
            QFile::remove(path);
        }
        QVERIFY(complaints > 0);
    }

    void newCatalogHasSchemaAndSettings()
    {
        Fixture f;
        QCOMPARE(f.store->schemaVersion(), builtInMigrations().last().version);
        QCOMPARE(f.store->scalar(QStringLiteral("PRAGMA foreign_keys")).toInt(), 1);
        QCOMPARE(f.store->scalar(QStringLiteral("PRAGMA journal_mode")).toString(), QStringLiteral("wal"));
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void migrationKeepsACopy()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("c.sqlite"));
        {
            auto store = Store::open(path);
        }
        QList<Migration> more = builtInMigrations();
        more.append({ int(more.size()) + 1, QStringLiteral("prueba"),
            { QStringLiteral("CREATE TABLE nueva (id INTEGER PRIMARY KEY) STRICT") } });
        {
            auto store = Store::open(path, more);
            QCOMPARE(store->schemaVersion(), int(more.size()));
        }
        QVERIFY(QFile::exists(path + QStringLiteral(".copia-v%1").arg(builtInMigrations().last().version)));
        // Con el programa antiguo, el catálogo nuevo no se abre.
        QVERIFY_THROWS_EXCEPTION(Error, Store::open(path));
    }

    // La ventana y la línea de órdenes a la vez, con un catálogo que todavía no existe.
    void severalOpenANewCatalogAtOnce()
    {
        for (int round = 0; round < 3; ++round) {
            QTemporaryDir dir;
            const QString path = dir.filePath(QStringLiteral("c.sqlite"));
            std::atomic<int> opened { 0 };
            QStringList errors;
            std::mutex mutex;
            std::vector<std::thread> threads;
            for (int i = 0; i < 6; ++i) {
                threads.emplace_back([&] {
                    try {
                        const auto store = Store::open(path);
                        if (store->schemaVersion() == builtInMigrations().last().version)
                            ++opened;
                    } catch (const Error &e) {
                        const std::lock_guard lock(mutex);
                        errors << e.message() + e.details();
                    }
                });
            }
            for (std::thread &t : threads)
                t.join();
            QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QLatin1Char('\n'))));
            QCOMPARE(opened.load(), 6);
        }
    }

    void foreignFilesAreRejected()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("otro.sqlite"));
        {
            auto store = Store::open(path);
            store->scalar(QStringLiteral("PRAGMA application_id = 1234"));
        }
        QVERIFY_THROWS_EXCEPTION(Error, Store::open(path));
    }

    void collectionsCannotOverlap()
    {
        Fixture f;
        QDir(f.dir.path()).mkpath(QStringLiteral("libros/dentro"));
        QDir(f.dir.path()).mkpath(QStringLiteral("libros2"));
        const auto add = [&](const QString &name) { f.store->addCollection({}, f.dir.filePath(name)); };
        QVERIFY_THROWS_EXCEPTION(Error, add(QStringLiteral("libros")));
        QVERIFY_THROWS_EXCEPTION(Error, add(QStringLiteral("libros/dentro")));
        QVERIFY_THROWS_EXCEPTION(Error, add(QStringLiteral("no-existe")));
        QVERIFY_THROWS_EXCEPTION(Error, f.store->addCollection({}, f.dir.path())); // contiene el catálogo
        add(QStringLiteral("libros2")); // «libros» no es un prefijo de carpeta de «libros2»
        // Un nombre repetido se numera.
        QDir(f.dir.path()).mkpath(QStringLiteral("otra"));
        const Collection c = f.store->addCollection(QStringLiteral("mis LIBROS"), f.dir.filePath(QStringLiteral("otra")));
        QCOMPARE(c.name, QStringLiteral("mis LIBROS (2)"));
    }

    void searchIgnoresCaseAccentsAndOrder()
    {
        Fixture f;
        f.store->insertBook(f.collection.id, file(QStringLiteral("a.epub"), 1),
            book(QStringLiteral("Los años del faro"), QStringLiteral("Gabriel García Márquez")));
        f.store->insertBook(f.collection.id, file(QStringLiteral("b.epub"), 2),
            book(QStringLiteral("La isla"), QStringLiteral("A. B. C. Ferrán"), QStringLiteral("Mares de Niebla")));

        QCOMPARE(titles(*f.store, QStringLiteral("garcia marq")), QStringList { QStringLiteral("Los años del faro") });
        QCOMPARE(titles(*f.store, QStringLiteral("MÁRQUEZ, gab")), QStringList { QStringLiteral("Los años del faro") });
        QCOMPARE(titles(*f.store, QStringLiteral("faro marquez")), QStringList { QStringLiteral("Los años del faro") });
        QCOMPARE(titles(*f.store, QStringLiteral("anos")), QStringList { QStringLiteral("Los años del faro") });
        QCOMPARE(titles(*f.store, QStringLiteral("abc ferr")), QStringList { QStringLiteral("La isla") });
        QCOMPARE(titles(*f.store, QStringLiteral("a b c f")), QStringList { QStringLiteral("La isla") });
        QCOMPARE(titles(*f.store, QStringLiteral("mares de n")), QStringList { QStringLiteral("La isla") });
        QCOMPARE(titles(*f.store, QStringLiteral("inventada")).size(), 2);
        QCOMPARE(titles(*f.store, QStringLiteral("no-esta")).size(), 0);
        QCOMPARE(titles(*f.store, QStringLiteral("\" OR *")).size(), 0);
        QCOMPARE(titles(*f.store, QStringLiteral("--")).size(), 0);
        QCOMPARE(titles(*f.store, QString()).size(), 2);
    }

    void orders()
    {
        Fixture f;
        f.store->insertBook(f.collection.id, file(QStringLiteral("a.epub"), 1),
            book(QStringLiteral("La zona"), QStringLiteral("Ana Alba"), QStringLiteral("Sagas")));
        f.store->insertBook(f.collection.id, file(QStringLiteral("b.epub"), 2),
            book(QStringLiteral("Aurora"), QStringLiteral("Zoe Zeta")));
        const QString zona = QStringLiteral("La zona");
        const QString aurora = QStringLiteral("Aurora");
        QCOMPARE(titles(*f.store, {}, SortOrder::Title), (QStringList { aurora, zona }));
        QCOMPARE(titles(*f.store, {}, SortOrder::Author), (QStringList { zona, aurora }));
        QCOMPARE(titles(*f.store, {}, SortOrder::Series), (QStringList { zona, aurora }));
        QCOMPARE(titles(*f.store, {}, SortOrder::Added), (QStringList { aurora, zona }));
        QCOMPARE(titles(*f.store, {}, SortOrder::Published).size(), 2);
    }

    void sameAuthorInTwoForms()
    {
        Fixture f;
        f.store->insertBook(f.collection.id, file(QStringLiteral("a.epub"), 1),
            book(QStringLiteral("Uno"), QStringLiteral("Asimov, Isaac")));
        f.store->insertBook(f.collection.id, file(QStringLiteral("b.epub"), 2),
            book(QStringLiteral("Dos"), QStringLiteral("Isaac Asimov")));
        QCOMPARE(f.store->totals().authors, 1);
    }

    void rescanNeverOverwritesCorrections()
    {
        Fixture f;
        const qint64 id = f.store->insertBook(f.collection.id, file(QStringLiteral("a.epub"), 1),
            book(QStringLiteral("Titlo mal"), QStringLiteral("Autor A")));
        const qint64 work = f.store->scalar(QStringLiteral("SELECT obra FROM edicion")).toLongLong();
        f.store->scalar(QStringLiteral("UPDATE obra SET titulo = 'Título bien' WHERE id = ?"), { work });
        f.store->scalar(QStringLiteral("INSERT INTO correccion (obra, campo) VALUES (?, 'titulo')"), { work });

        f.store->updateBook(id, file(QStringLiteral("a.epub"), 9),
            book(QStringLiteral("Otro título"), QStringLiteral("Autor B")));
        const auto view = f.store->book(work);
        QVERIFY(view.has_value());
        QCOMPARE(view->title, QStringLiteral("Título bien"));
        QCOMPARE(view->authors, QStringList { QStringLiteral("Autor B") }); // no estaba corregido
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT valor FROM metadato_extraido WHERE campo = 'titulo'")).toString(),
            QStringLiteral("Otro título"));
        QCOMPARE(titles(*f.store, QStringLiteral("bien")).size(), 1);
        QCOMPARE(titles(*f.store, QStringLiteral("otro")).size(), 0);
    }

    void missingBooksAreKeptButNotListed()
    {
        Fixture f;
        const qint64 id = f.store->insertBook(
            f.collection.id, file(QStringLiteral("a.epub"), 1), book(QStringLiteral("Uno"), QStringLiteral("A B")));
        f.store->markMissing(id);
        QCOMPARE(titles(*f.store, QStringLiteral("uno")).size(), 0);
        QCOMPARE(f.store->totals().missing, 1);
        f.store->markPresent(id);
        QCOMPARE(titles(*f.store, QStringLiteral("uno")).size(), 1);
    }

    void unavailableIsDerivedFromTheCollection()
    {
        Fixture f;
        const qint64 id = f.store->insertBook(
            f.collection.id, file(QStringLiteral("a.epub"), 1), book(QStringLiteral("Uno"), QStringLiteral("A B")));
        const auto state = [&] {
            return f.store->scalar(QStringLiteral("SELECT estado FROM fichero_estado WHERE id = ?"), { id }).toString();
        };
        f.store->setCollectionAvailable(f.collection.id, false);
        QCOMPARE(state(), QStringLiteral("no disponible"));
        QCOMPARE(titles(*f.store, QStringLiteral("uno")).size(), 1); // se sigue viendo (E-9)
        f.store->setCollectionAvailable(f.collection.id, true);
        QCOMPARE(state(), QStringLiteral("presente"));
        f.store->setAccessible(id, false);
        QCOMPARE(state(), QStringLiteral("no disponible"));
    }

    // `visible` lo mantienen los disparadores, también al cambiar un fichero o una edición
    // de obra, como hará la agrupación (M-6).
    void visibilityFollowsTheFiles()
    {
        Fixture f;
        const qint64 one = f.store->insertBook(
            f.collection.id, file(QStringLiteral("a.epub"), 1), book(QStringLiteral("Uno"), QStringLiteral("A B")));
        f.store->insertBook(
            f.collection.id, file(QStringLiteral("b.epub"), 2), book(QStringLiteral("Dos"), QStringLiteral("A B")));
        const auto visible = [&](const char *title) {
            return f.store->scalar(QStringLiteral("SELECT visible FROM obra WHERE titulo = ?"), { QLatin1String(title) })
                .toInt();
        };
        QCOMPARE(visible("Uno"), 1);
        f.store->scalar(QStringLiteral("UPDATE edicion SET obra = (SELECT id FROM obra WHERE titulo = 'Dos')"));
        QCOMPARE(visible("Uno"), 0);
        QCOMPARE(visible("Dos"), 1);
        f.store->markMissing(one);
        QCOMPARE(visible("Dos"), 1); // le queda el otro fichero
        f.store->scalar(QStringLiteral("DELETE FROM fichero WHERE ruta = 'b.epub'"));
        QCOMPARE(visible("Dos"), 0);
        f.store->markPresent(one);
        QCOMPARE(visible("Dos"), 1);
    }

    void removingACollectionLeavesNothingBehind()
    {
        Fixture f;
        f.store->insertBook(f.collection.id, file(QStringLiteral("a.epub"), 1),
            book(QStringLiteral("Uno"), QStringLiteral("A B"), QStringLiteral("S")));
        f.store->removeCollection(f.collection.id);
        for (const char *table :
            { "fichero", "edicion", "obra", "autor", "serie", "etiqueta", "metadato_extraido", "indice_metadatos" }) {
            QCOMPARE(f.store->scalar(QStringLiteral("SELECT count(*) FROM %1").arg(QLatin1String(table))).toInt(), 0);
        }
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void transactionsRollBack()
    {
        Fixture f;
        try {
            Store::Transaction t(*f.store);
            f.store->insertBook(
                f.collection.id, file(QStringLiteral("a.epub"), 1), book(QStringLiteral("Uno"), QStringLiteral("A B")));
            throw std::runtime_error("a medias");
        } catch (const std::runtime_error &) {
        }
        QCOMPARE(f.store->totals().files, 0);
        QCOMPARE(titles(*f.store, QStringLiteral("uno")).size(), 0);
    }

    // NF-1 con 20 000 libros: el margen es amplio porque los ordenadores de integración
    // continua son lentos, pero un mal plan de consulta tarda diez veces más.
    void searchIsFast()
    {
        Fixture f;
        {
            Store::Transaction t(*f.store);
            for (int i = 0; i < 20000; ++i) {
                f.store->insertBook(f.collection.id, file(QStringLiteral("%1.epub").arg(i), quint64(i)),
                    book(QStringLiteral("Libro número %1 de aventuras").arg(i), QStringLiteral("Ana Pérez")));
            }
            t.commit();
        }
        for (const SortOrder order :
            { SortOrder::Title, SortOrder::Author, SortOrder::Series, SortOrder::Published, SortOrder::Added }) {
            for (const char *text : { "", "a", "ana pere", "aventuras 1999" }) {
                SearchQuery q;
                q.text = QString::fromUtf8(text);
                q.order = order;
                QElapsedTimer timer;
                timer.start();
                search(*f.store, q);
                QVERIFY2(timer.elapsed() < allowed(300), qPrintable(QStringLiteral("%1 ms").arg(timer.elapsed())));
            }
        }
    }

    // Un nombre de fichero de prueba con los caracteres más incómodos (NF-12).
    void anyUnicodeNameIsStored()
    {
        Fixture f;
        const QString name = QStringLiteral("日本語 'comillas\" 😀 %s;--.epub");
        f.store->insertBook(f.collection.id, file(name, 1), book(QStringLiteral("日本語"), QStringLiteral("村上 春樹")));
        QCOMPARE(titles(*f.store, QStringLiteral("日本")).size(), 1);
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT ruta FROM fichero")).toString(), name);
    }
};

QTEST_GUILESS_MAIN(TestStore)
#include "tst_store.moc"
