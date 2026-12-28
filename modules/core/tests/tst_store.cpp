// El almacén: abrir, migrar, colecciones, libros, correcciones y búsqueda.

#include "TimeLimit.hpp"
#include "libros/Errors.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <random>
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

// Lo que tiene que dar cada filtro, dicho de la manera más directa, aunque no sirva para un catálogo grande: de cada
// libro se pregunta si cumple.
QString plainCondition(const SearchFilter &f)
{
    QString where = QStringLiteral("o.visible = 1");
    const auto year = [](int y) { return QStringLiteral("%1").arg(y, 4, 10, QLatin1Char('0')); };
    if (f.collectionId || !f.folder.isEmpty() || !f.format.isEmpty()) {
        QString file = QStringLiteral("f.estado <> 'desaparecido'");
        if (f.collectionId)
            file += QStringLiteral(" AND f.coleccion = %1").arg(*f.collectionId);
        if (!f.folder.isEmpty())
            file += QStringLiteral(" AND instr(f.ruta, '%1/') = 1").arg(f.folder);
        if (!f.format.isEmpty())
            file += QStringLiteral(" AND f.formato = '%1'").arg(f.format);
        where += QStringLiteral(" AND EXISTS (SELECT 1 FROM edicion e JOIN fichero f ON f.edicion = e.id WHERE e.obra = o.id AND %1)").arg(file);
    }
    if (!f.language.isEmpty())
        where += QStringLiteral(" AND EXISTS (SELECT 1 FROM edicion e WHERE e.obra = o.id AND e.idioma = '%1')").arg(f.language);
    if (f.authorId)
        where += QStringLiteral(" AND EXISTS (SELECT 1 FROM obra_autor a WHERE a.obra = o.id AND a.autor = %1)").arg(*f.authorId);
    if (f.seriesId)
        where += QStringLiteral(" AND o.serie = %1").arg(*f.seriesId);
    if (f.tagId)
        where += QStringLiteral(" AND EXISTS (SELECT 1 FROM obra_etiqueta t WHERE t.obra = o.id AND t.etiqueta = %1)").arg(*f.tagId);
    if (f.yearFrom || f.yearTo)
        where += QStringLiteral(" AND EXISTS (SELECT 1 FROM edicion e WHERE e.obra = o.id AND e.fecha <> '' AND e.fecha >= '%1' "
                                "AND e.fecha < '%2')").arg(year(f.yearFrom), f.yearTo ? year(f.yearTo + 1) : QStringLiteral("a"));
    switch (f.maintenance) {
    case Maintenance::None:
    case Maintenance::ProbableDuplicates: // se mira aparte
        break;
    case Maintenance::Incomplete:
        where += QStringLiteral(" AND o.datos_incompletos = 1");
        break;
    case Maintenance::NoCover:
        where += QStringLiteral(" AND NOT EXISTS (SELECT 1 FROM edicion e JOIN fichero f ON f.edicion = e.id WHERE e.obra = o.id "
                                "AND f.estado <> 'desaparecido' AND (f.portada <> '' OR f.firma_externa <> 0 OR f.formato IN ('cbz', 'cbr')))");
        break;
    case Maintenance::NoAuthor:
        where += QStringLiteral(" AND NOT EXISTS (SELECT 1 FROM obra_autor a WHERE a.obra = o.id AND a.papel = 'autor')");
        break;
    case Maintenance::NoLanguage:
        where += QStringLiteral(" AND NOT EXISTS (SELECT 1 FROM edicion e WHERE e.obra = o.id AND e.idioma <> '')");
        break;
    case Maintenance::ExactDuplicates:
        where += QStringLiteral(" AND EXISTS (SELECT 1 FROM edicion e JOIN fichero f ON f.edicion = e.id JOIN fichero g "
                                "ON g.huella_completa = f.huella_completa AND g.tamano = f.tamano AND g.id <> f.id "
                                "WHERE e.obra = o.id AND f.estado <> 'desaparecido' AND g.estado <> 'desaparecido')");
        break;
    case Maintenance::Corrected:
        where += QStringLiteral(" AND (EXISTS (SELECT 1 FROM correccion c WHERE c.obra = o.id) OR EXISTS "
                                "(SELECT 1 FROM correccion c WHERE c.edicion = (SELECT f.edicion FROM edicion e JOIN fichero f "
                                "ON f.edicion = e.id JOIN obra p ON p.id = e.obra WHERE e.obra = o.id "
                                "ORDER BY (f.id IS p.principal) DESC, f.id LIMIT 1)))");
        break;
    case Maintenance::Grouped:
        where += QStringLiteral(" AND (SELECT count(*) FROM edicion e WHERE e.obra = o.id) > 1");
        break;
    }
    return where;
}

constexpr std::array allOrders { SortOrder::Title, SortOrder::Author, SortOrder::Series, SortOrder::Published, SortOrder::Added };

QList<qint64> numbers(const QVariant &joined)
{
    QList<qint64> ids;
    const QStringList parts = joined.toString().split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &part : parts)
        ids << part.toLongLong();
    return ids;
}

QList<qint64> plainSearch(Store &store, const SearchFilter &filter, SortOrder order, const QString &match)
{
    static const char *const orders[] { "o.titulo_orden, o.id", "o.autor_orden, o.titulo_orden, o.id",
        "o.serie_orden IS NULL, o.serie_orden, o.posicion_serie, o.titulo_orden, o.id",
        "o.fecha_orden DESC, o.titulo_orden, o.id", "o.incorporada DESC, o.id DESC" };
    QString where = plainCondition(filter);
    QVariantList values;
    if (!match.isEmpty()) {
        where += QStringLiteral(" AND o.id IN (SELECT rowid FROM indice_metadatos WHERE indice_metadatos MATCH ?)");
        values << match;
    }
    return numbers(store.scalar(QStringLiteral("SELECT group_concat(id, ',') FROM (SELECT o.id AS id FROM obra o WHERE %1 ORDER BY %2)")
                                    .arg(where, QLatin1String(orders[int(order)])),
        values));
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

    // Las colecciones de antes son de libros del usuario: en ellas no se guarda nada (E-11).
    void olderCollectionsAreNotForConvertedBooks()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("c.sqlite"));
        QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("libros")));
        {
            QList<Migration> four = builtInMigrations().mid(0, 4);
            auto old = Store::open(path, four);
            QCOMPARE(old->schemaVersion(), 4);
            // Como lo hacía aquella versión, que no conocía la columna.
            old->scalar(QStringLiteral("INSERT INTO coleccion (nombre, nombre_clave, raiz, raiz_clave, creada) "
                                       "VALUES ('Mis libros', 'mis libros', ?, ?, '2026-01-01') RETURNING id"),
                { dir.filePath(QStringLiteral("libros")), dir.filePath(QStringLiteral("libros/")) });
        }
        const auto store = Store::open(path);
        QCOMPARE(store->schemaVersion(), builtInMigrations().last().version);
        const QList<Collection> all = store->collections();
        QCOMPARE(all.size(), 1);
        QCOMPARE(all.first().name, QStringLiteral("Mis libros"));
        QVERIFY(!all.first().converted);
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

    // Buscar no es una consulta, sino varias que se cruzan: tienen que dar lo mismo que preguntar libro por libro.
    void everyFilterGivesWhatItSays()
    {
        Fixture f;
        QDir(f.dir.path()).mkpath(QStringLiteral("otros"));
        const qint64 other = f.store->addCollection(QStringLiteral("Otros"), f.dir.filePath(QStringLiteral("otros"))).id;
        std::mt19937 random(20261220);
        const auto below = [&](int n) { return int(random() % unsigned(n)); };
        const QStringList folders { QString(), QStringLiteral("Novela"), QStringLiteral("Ensayo"), QStringLiteral("novela corta") };
        const QStringList formats { QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("cbz") };
        const QStringList languages { QString(), QStringLiteral("es"), QStringLiteral("en"), QStringLiteral("ca") };
        const QStringList words { QStringLiteral("faro"), QStringLiteral("El mar"), QStringLiteral("Árbol"), QStringLiteral("invierno") };
        const QStringList people { QString(), QStringLiteral("Julio Ferrán"), QStringLiteral("Eva Nadal"), QStringLiteral("Ana Pérez") };
        QList<qint64> files;
        {
            Store::Transaction t(*f.store);
            for (int i = 0; i < 400; ++i) {
                const QString folder = folders[below(4)];
                FileData data = file((folder.isEmpty() ? QString() : folder + QLatin1Char('/')) + QStringLiteral("%1.x").arg(i), quint64(i));
                data.format = formats[below(3)];
                data.externalSignature = below(8) == 0 ? 7 : 0;
                ResolvedBook b = book(words[below(4)] + QLatin1Char(' ') + words[below(4)], people[below(4)],
                    below(3) == 0 ? QStringLiteral("Serie %1").arg(below(4)) : QString());
                if (below(4) == 0)
                    b.people.append({ parseAuthor(QStringLiteral("Eva Nadal")), Role::Illustrator });
                b.missingAuthor = b.people.isEmpty();
                b.seriesIndex = b.series.isEmpty() ? std::nullopt : std::optional<double>(below(5));
                b.extracted.language = languages[below(4)];
                b.extracted.date = below(3) == 0 ? QString() : QStringLiteral("%1-05").arg(1990 + below(20));
                b.extracted.tags = below(2) == 0 ? QStringList() : QStringList { QStringLiteral("Tema %1").arg(below(4)) };
                b.extracted.isbn = below(6) == 0 ? QStringLiteral("978000000%1").arg(below(9)) : QString();
                b.extracted.coverPath = below(2) == 0 ? QString() : QStringLiteral("portada.jpg");
                b.current = b.extracted;
                files << f.store->insertBook(below(3) == 0 ? other : f.collection.id, data, b);
            }
            for (const qint64 id : std::as_const(files)) {
                if (below(3) == 0)
                    f.store->setFullHash(id, quint64(below(40)));
                if (below(10) == 0)
                    f.store->markMissing(id);
            }
            t.commit();
        }
        const QList<qint64> all = f.store->searchIds({}, SortOrder::Added);
        for (int i = 0; i < 25; ++i)
            f.store->groupWorks({ { all[2 * i], all[2 * i + 1] } });
        for (int i = 60; i < 80; ++i) {
            BookEdit edit;
            edit.language = QStringLiteral("fr");
            f.store->editBooks({ all[i] }, edit);
        }
        f.store->setCollectionAvailable(other, false);

        const auto one = [&](const char *table) {
            return f.store->scalar(QStringLiteral("SELECT id FROM %1 ORDER BY id LIMIT 1 OFFSET %2").arg(QLatin1String(table)).arg(below(3))).toLongLong();
        };
        int found = 0;
        for (int i = 0; i < 600; ++i) {
            SearchFilter filter;
            // Primero de uno en uno, y luego unos cuantos a la vez.
            const auto wants = [&](int which) { return i < 220 ? i % 11 == which : below(5) == 0; };
            if (wants(0))
                filter.collectionId = below(2) == 0 ? other : f.collection.id;
            if (wants(1)) {
                filter.collectionId = below(2) == 0 ? other : f.collection.id;
                filter.folder = folders[1 + below(3)];
            }
            if (wants(2))
                filter.format = formats[below(3)];
            if (wants(3))
                filter.language = languages[1 + below(3)];
            if (wants(4))
                filter.authorId = one("autor");
            if (wants(5))
                filter.seriesId = one("serie");
            if (wants(6))
                filter.tagId = one("etiqueta");
            if (wants(7))
                filter.yearFrom = 1990 + below(20);
            if (wants(8))
                filter.yearTo = 1990 + below(20);
            if (wants(9) || wants(10))
                filter.maintenance = Maintenance(1 + below(8));
            const QString match = below(3) == 0 ? matchExpression(words[below(4)]) : QString();
            const SortOrder order = allOrders[size_t(below(5))];

            QList<qint64> expected = plainSearch(*f.store, filter, order, match);
            if (filter.maintenance == Maintenance::ProbableDuplicates) {
                QSet<qint64> likely;
                const QList<DuplicateGroup> groups = f.store->duplicateGroups();
                for (const DuplicateGroup &group : groups)
                    likely.unite(QSet<qint64>(group.workIds.cbegin(), group.workIds.cend()));
                expected.removeIf([&](qint64 id) { return !likely.contains(id); });
            }
            found += expected.isEmpty() ? 0 : 1;
            QVERIFY2(f.store->searchIds(match, order, filter) == expected,
                qPrintable(QStringLiteral("%1: %2").arg(i).arg(plainCondition(filter))));
        }
        QVERIFY2(found > 300, qPrintable(QString::number(found))); // que no estén casi todos vacíos

        // Y cada recuento del panel dice los que salen al elegirlo.
        const auto count = [&](const SearchFilter &filter) { return qint64(f.store->searchIds({}, SortOrder::Title, filter).size()); };
        const Facets facets = f.store->facets();
        QCOMPARE(facets.books, count({}));
        QCOMPARE(facets.collections.size(), 2);
        QCOMPARE(facets.formats.size(), 3);
        QCOMPARE(facets.languages.size(), 4);
        for (const CollectionFacet &c : facets.collections) {
            SearchFilter filter;
            filter.collectionId = c.collection.id;
            QCOMPARE(c.count, count(filter));
            QCOMPARE(c.folders.size(), 3);
            for (const Facet &folder : c.folders) {
                filter.folder = folder.name;
                QCOMPARE(folder.count, count(filter));
            }
        }
        for (const Facet &facet : facets.formats) {
            SearchFilter filter;
            filter.format = facet.name;
            QCOMPARE(facet.count, count(filter));
        }
        for (const Facet &facet : facets.languages) {
            SearchFilter filter;
            filter.language = facet.name;
            QCOMPARE(facet.count, count(filter));
        }
        for (const Facet &facet : facets.tags) {
            SearchFilter filter;
            filter.tagId = facet.id;
            QCOMPARE(facet.count, count(filter));
        }
        const QList<AuthorInfo> authors = f.store->authors();
        QCOMPARE(authors.size(), 3);
        for (const AuthorInfo &author : authors) {
            SearchFilter filter;
            filter.authorId = author.id;
            QCOMPARE(author.books, count(filter));
        }
    }

    // Lo que se guarda de una búsqueda para la siguiente no puede quedarse viejo, lo cambie quien lo cambie.
    void searchesFollowTheCatalog()
    {
        Fixture f;
        const auto add = [&](Store &store, const QString &name) {
            return store.insertBook(f.collection.id, file(name, 1), book(name, QStringLiteral("Eva Nadal")));
        };
        SearchFilter filter;
        filter.collectionId = f.collection.id;
        const auto count = [&] {
            const qsizetype filtered = f.store->searchIds({}, SortOrder::Title, filter).size();
            return filtered == f.store->searchIds({}, SortOrder::Title).size() ? filtered : -1;
        };
        add(*f.store, QStringLiteral("uno"));
        QCOMPARE(count(), 1);
        const qint64 two = add(*f.store, QStringLiteral("dos")); // esta conexión
        QCOMPARE(count(), 2);
        const auto another = Store::open(f.store->path());
        add(*another, QStringLiteral("tres")); // otra
        QCOMPARE(count(), 3);
        {
            Store::Transaction t(*f.store);
            add(*f.store, QStringLiteral("cuatro"));
            QCOMPARE(count(), 4); // sin acabar
        }
        QCOMPARE(count(), 3); // y deshecho
        another->markMissing(two);
        QCOMPARE(count(), 2);
        filter.maintenance = Maintenance::ProbableDuplicates;
        QCOMPARE(f.store->searchIds({}, SortOrder::Title, filter).size(), 0);
        add(*another, QStringLiteral("uno "));
        QCOMPARE(f.store->searchIds({}, SortOrder::Title, filter).size(), 2);
    }

    // Ningún filtro puede costar un paso por cada libro y fichero: con un catálogo grande son minutos, y la
    // ventana deja de responder a lo que se busca.
    void noFilterIsSlow()
    {
        Fixture f;
        QDir(f.dir.path()).mkpath(QStringLiteral("otros"));
        const qint64 other = f.store->addCollection(QStringLiteral("Otros"), f.dir.filePath(QStringLiteral("otros"))).id;
        constexpr int books = 20000;
        {
            Store::Transaction t(*f.store);
            for (int i = 0; i < books; ++i) {
                ResolvedBook b = book(QStringLiteral("Libro número %1").arg(i / 2), QStringLiteral("Ana Pérez %1").arg(i % 500), QStringLiteral("Serie %1").arg(i % 100));
                b.extracted.isbn = QStringLiteral("9780000000002"); // de relleno: todos el mismo
                b.extracted.date = QString::number(1950 + i % 70);
                b.current = b.extracted;
                const qint64 id = f.store->insertBook(i % 10 == 0 ? other : f.collection.id,
                    file(QStringLiteral("carpeta %1/%2.epub").arg(i % 3).arg(i), quint64(i)), b);
                f.store->setFullHash(id, quint64(i / 3));
            }
            t.commit();
        }
        QElapsedTimer timer;
        const auto tooSlow = [&](qint64 ms) { return timer.elapsed() >= allowed(ms); };
        const auto took = [&](const char *what) { return qPrintable(QStringLiteral("%1: %2 ms").arg(QLatin1String(what)).arg(timer.elapsed())); };

        QList<std::pair<const char *, SearchFilter>> filters { { "ninguno", {} } };
        const auto add = [&](const char *name, const std::function<void(SearchFilter &)> &set) {
            SearchFilter filter;
            set(filter);
            filters.append({ name, filter });
        };
        add("colección", [&](SearchFilter &s) { s.collectionId = f.collection.id; });
        add("carpeta", [&](SearchFilter &s) { s.collectionId = f.collection.id; s.folder = QStringLiteral("carpeta 1"); });
        add("formato", [&](SearchFilter &s) { s.collectionId = f.collection.id; s.format = QStringLiteral("epub"); });
        add("idioma", [&](SearchFilter &s) { s.language = QStringLiteral("es"); });
        add("autor", [&](SearchFilter &s) { s.authorId = 1; });
        add("serie", [&](SearchFilter &s) { s.seriesId = 1; });
        add("etiqueta", [&](SearchFilter &s) { s.tagId = 1; });
        add("años", [&](SearchFilter &s) { s.yearFrom = 1960; s.yearTo = 1999; });
        for (int i = 1; i <= int(Maintenance::Grouped); ++i) {
            if (Maintenance(i) != Maintenance::ProbableDuplicates)
                add("mantenimiento", [&](SearchFilter &s) { s.maintenance = Maintenance(i); });
        }
        for (const auto &[name, filter] : std::as_const(filters)) {
            for (const SortOrder order : allOrders) {
                for (const char *text : { "", "libro" }) {
                    const std::unique_ptr<Store> fresh = Store::open(f.store->path()); // sin nada guardado
                    SearchQuery q;
                    q.text = QString::fromUtf8(text);
                    q.order = order;
                    q.filter = filter;
                    timer.start();
                    search(*fresh, q);
                    QVERIFY2(!tooSlow(400), took(name));
                }
            }
        }
        const QList<qint64> ids = f.store->searchIds({}, SortOrder::Title);
        QCOMPARE(ids.size(), books);
        timer.start();
        for (int i = 0; i < 50; ++i)
            QVERIFY(f.store->book(ids[i * 300]));
        QVERIFY2(!tooSlow(1000), took("ficha"));
        timer.start();
        f.store->facets();
        QVERIFY2(!tooSlow(1000), took("recuentos"));
        timer.start();
        f.store->authors();
        QVERIFY2(!tooSlow(1000), took("autores"));
        timer.start();
        f.store->duplicateGroups();
        QVERIFY2(!tooSlow(2000), took("repetidos"));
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
