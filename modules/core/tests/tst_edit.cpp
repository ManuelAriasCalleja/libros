// Correcciones, agrupación, autores y deshacer.

#include "libros/Errors.hpp"
#include "libros/Resolve.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTest>

#include <mutex>
#include <thread>
#include <vector>

using namespace libros;

namespace {

struct Fixture {
    QTemporaryDir dir;
    std::unique_ptr<Store> store;
    Collection collection;
    int files = 0;

    Fixture()
    {
        QDir(dir.path()).mkpath(QStringLiteral("libros"));
        store = Store::open(dir.filePath(QStringLiteral("datos/c.sqlite")));
        collection = store->addCollection(QStringLiteral("Mis libros"), dir.filePath(QStringLiteral("libros")));
    }

    static FileData file(const QString &path, quint64 hash, qint64 mtime = 5)
    {
        FileData f;
        f.path = path;
        f.format = path.section(QLatin1Char('.'), -1);
        f.size = 1000;
        f.mtimeMs = mtime;
        f.quickHash = hash;
        f.readerVersion = 1;
        return f;
    }

    static BookMetadata metadata(const QString &title, const QStringList &authors)
    {
        BookMetadata m;
        m.title = title;
        for (const QString &a : authors)
            m.contributors.append({ a, {}, Role::Author });
        m.language = QStringLiteral("es");
        return m;
    }

    // Como el escáner: resuelve los metadatos y guarda el libro. Devuelve la obra.
    qint64 add(const BookMetadata &m, const QString &path = {}, quint64 hash = 0)
    {
        ++files;
        const QString name = path.isEmpty() ? QStringLiteral("f%1.epub").arg(files) : path;
        const auto book = resolveBook(m, std::nullopt, {}, name, [](const QString &) { return false; });
        const qint64 id = store->insertBook(collection.id, file(name, hash ? hash : quint64(files) * 1000), book);
        return store->scalar(QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion "
                                            "WHERE f.id = ?"),
            { id }).toLongLong();
    }

    qint64 add(const QString &title, const QString &author)
    {
        return add(metadata(title, author.isEmpty() ? QStringList() : QStringList { author }));
    }

    // Vuelve a leer el fichero de una obra, como si hubiera cambiado.
    void rescan(qint64 work, const BookMetadata &m, qint64 mtime)
    {
        qint64 id = 0;
        id = store->scalar(QStringLiteral("SELECT min(f.id) FROM fichero f JOIN edicion e ON e.id = f.edicion "
                                          "WHERE e.obra = ?"), { work }).toLongLong();
        const QString path = store->scalar(QStringLiteral("SELECT ruta FROM fichero WHERE id = ?"), { id }).toString();
        store->updateBook(id, file(path, quint64(mtime), mtime),
            resolveBook(m, std::nullopt, {}, path, [](const QString &) { return false; }));
    }

    BookView book(qint64 id) { return store->book(id).value_or(BookView()); }

    QStringList titles(const QString &text, Maintenance maintenance = Maintenance::None)
    {
        SearchQuery q;
        q.text = text;
        q.filter.maintenance = maintenance;
        QStringList out;
        const SearchResult result = search(*store, q);
        for (const SearchRow &row : result.rows)
            out << row.title;
        return out;
    }

    // Todo lo que una operación puede cambiar. Los autores, series y etiquetas que se crean al
    // corregir se quedan aunque se deshaga (no se ven, porque no son de ningún libro).
    QStringList dump()
    {
        QStringList out;
        const auto table = [&](const char *name, const char *sql) {
            QStringList rows;
            const QString text = store->scalar(QString::fromLatin1(sql)).toString();
            out << QStringLiteral("%1: %2").arg(QLatin1String(name), text);
        };
        table("obra", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(id, titulo, visible, titulo_orden, "
                      "autor_orden, serie_orden, fecha_orden, serie, posicion_serie, datos_incompletos, descripcion, "
                      "principal) AS r FROM obra ORDER BY id)");
        table("edicion", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(id, obra, idioma, editorial, fecha, "
                         "isbn, obra_previa) AS r FROM edicion ORDER BY id)");
        table("correccion", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(obra, edicion, campo) AS r "
                            "FROM correccion ORDER BY obra, edicion, campo)");
        table("obra_autor", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(obra, papel, autor, orden) AS r "
                            "FROM obra_autor ORDER BY obra, papel, autor)");
        table("obra_etiqueta", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(obra, etiqueta, origen) AS r "
                               "FROM obra_etiqueta ORDER BY obra, etiqueta)");
        table("distinto", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(menor, mayor) AS r FROM distinto "
                          "ORDER BY menor, mayor)");
        table("autor", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(a.id, a.nombre, a.nombre_orden, "
                       "(SELECT group_concat(clave) FROM (SELECT clave FROM autor_alias x WHERE x.autor = a.id "
                       "ORDER BY clave))) AS r FROM autor a WHERE a.id IN (SELECT autor FROM obra_autor) ORDER BY a.id)");
        table("indice", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(rowid, titulo, autores, serie, "
                        "etiquetas, editorial, isbn, contenido) AS r FROM indice_metadatos ORDER BY rowid)");
        table("fichero", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(id, edicion, ruta, estado) AS r "
                         "FROM fichero ORDER BY id)");
        return out;
    }
};

BookEdit titleEdit(const QString &title)
{
    BookEdit e;
    e.title = title;
    return e;
}

} // namespace

class TestEdit : public QObject {
    Q_OBJECT

private slots:
    void editingOneBook()
    {
        Fixture f;
        const qint64 id = f.add(QStringLiteral("Titlo mal"), QStringLiteral("Ana Mal"));
        BookEdit e;
        e.title = QStringLiteral("  El   título bien ");
        e.authors = QStringList { QStringLiteral("Nadal, Eva"), QStringLiteral("Julio Ferrán") };
        e.series = QStringLiteral("Faros");
        e.seriesIndex = std::optional<double>(2.5);
        e.language = QStringLiteral("en");
        e.publisher = QStringLiteral("Editorial Inventada");
        e.date = QStringLiteral("1985");
        e.isbn = QStringLiteral("0-306-40615-2");
        e.description = QStringLiteral("Un faro.");
        e.tags = QStringList { QStringLiteral("Mar"), QStringLiteral("mar"), QStringLiteral("Viajes") };
        QCOMPARE(f.store->editBooks({ id }, e), 1);
        const BookView b = f.book(id);
        QCOMPARE(b.title, QStringLiteral("El título bien"));
        QCOMPARE(b.authors, (QStringList { QStringLiteral("Eva Nadal"), QStringLiteral("Julio Ferrán") }));
        QCOMPARE(b.series, QStringLiteral("Faros"));
        QCOMPARE(b.seriesIndex, std::optional(2.5));
        QCOMPARE(b.language, QStringLiteral("en"));
        QCOMPARE(b.publisher, QStringLiteral("Editorial Inventada"));
        QCOMPARE(b.date, QStringLiteral("1985"));
        QCOMPARE(b.isbn, QStringLiteral("9780306406157"));
        QCOMPARE(b.description, QStringLiteral("Un faro."));
        QCOMPARE(b.tags, (QStringList { QStringLiteral("Mar"), QStringLiteral("Viajes") }));
        QCOMPARE(b.corrected.size(), 9);
        QCOMPARE(f.titles(QStringLiteral("nadal titulo bien")).size(), 1);
        QCOMPARE(f.titles(QStringLiteral("mal")).size(), 0);
        // Lo que decía el fichero no se pierde.
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT valor FROM metadato_extraido WHERE campo = 'titulo'")).toString(),
            QStringLiteral("Titlo mal"));
    }

    void onlyWhatChangesIsCorrected()
    {
        Fixture f;
        const qint64 id = f.add(QStringLiteral("Uno"), QStringLiteral("Ana"));
        QCOMPARE(f.store->editBooks({ id }, titleEdit(QStringLiteral("Uno"))), 0);
        QVERIFY(f.book(id).corrected.isEmpty());
        QVERIFY(!f.store->lastChange().has_value());
        QCOMPARE(f.store->editBooks({ id }, titleEdit(QStringLiteral("Dos"))), 1);
        QCOMPARE(f.book(id).corrected, QStringList { QStringLiteral("titulo") });
    }

    void invalidValuesAreExplained()
    {
        Fixture f;
        const qint64 id = f.add(QStringLiteral("Uno"), QStringLiteral("Ana"));
        const QStringList before = f.dump();
        BookEdit e;
        e.title = QStringLiteral("  ");
        QVERIFY_THROWS_EXCEPTION(Error, f.store->editBooks({ id }, e));
        e = {};
        e.title = QStringLiteral("Otro");
        e.isbn = QStringLiteral("1234");
        QVERIFY_THROWS_EXCEPTION(Error, f.store->editBooks({ id }, e));
        e = {};
        e.date = QStringLiteral("ayer");
        QVERIFY_THROWS_EXCEPTION(Error, f.store->editBooks({ id }, e));
        QCOMPARE(f.dump(), before);
    }

    void aValueCanBeCleared()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("Uno"), { QStringLiteral("Ana") });
        m.publisher = QStringLiteral("Mala");
        m.series = QStringLiteral("S");
        m.seriesIndex = 3;
        const qint64 id = f.add(m);
        BookEdit e;
        e.publisher = QString();
        e.series = QString();
        f.store->editBooks({ id }, e);
        QVERIFY(f.book(id).publisher.isEmpty());
        QVERIFY(f.book(id).series.isEmpty());
        QVERIFY(!f.book(id).seriesIndex.has_value());
        // Y un reescaneo no lo vuelve a poner (M-3).
        f.rescan(id, m, 99);
        QVERIFY(f.book(id).publisher.isEmpty());
        QVERIFY(f.book(id).series.isEmpty());
    }

    void severalBooksAtOnce()
    {
        Fixture f;
        BookMetadata tagged = Fixture::metadata(QStringLiteral("Uno"), { QStringLiteral("Ana") });
        tagged.tags = { QStringLiteral("Vieja"), QStringLiteral("Buena") };
        const qint64 a = f.add(tagged);
        const qint64 b = f.add(QStringLiteral("Dos"), QStringLiteral("Ana"));
        BookEdit e;
        e.language = QStringLiteral("ca");
        e.addTags = { QStringLiteral("Mar") };
        e.removeTags = { QStringLiteral("vieja") };
        QCOMPARE(f.store->editBooks({ a, b, 9999 }, e), 2);
        QCOMPARE(f.book(a).title, QStringLiteral("Uno"));
        QCOMPARE(f.book(a).tags, (QStringList { QStringLiteral("Buena"), QStringLiteral("Mar") }));
        QCOMPARE(f.book(b).tags, QStringList { QStringLiteral("Mar") });
        QCOMPARE(f.book(b).language, QStringLiteral("ca"));
        QCOMPARE(f.store->lastChange()->count, 2);
        f.store->undo();
        QCOMPARE(f.book(a).tags, (QStringList { QStringLiteral("Buena"), QStringLiteral("Vieja") }));
        QCOMPARE(f.book(b).language, QStringLiteral("es"));
    }

    void translatorsAreKept()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("Uno"), { QStringLiteral("Ana") });
        m.contributors.append({ QStringLiteral("Eva Traductora"), {}, Role::Translator });
        const qint64 id = f.add(m);
        BookEdit e;
        e.authors = QStringList { QStringLiteral("Julio Ferrán") };
        f.store->editBooks({ id }, e);
        QCOMPARE(f.book(id).authors,
            (QStringList { QStringLiteral("Julio Ferrán"), QStringLiteral("Eva Traductora (traductor)") }));
    }

    void rescanKeepsCorrectionsAndUpdatesTheRest()
    {
        Fixture f;
        const qint64 id = f.add(QStringLiteral("Uno"), QStringLiteral("Ana"));
        f.store->editBooks({ id }, titleEdit(QStringLiteral("Mío")));
        BookMetadata m = Fixture::metadata(QStringLiteral("Uno v2"), { QStringLiteral("Eva") });
        m.publisher = QStringLiteral("Nueva");
        f.rescan(id, m, 99);
        QCOMPARE(f.book(id).title, QStringLiteral("Mío"));
        QCOMPARE(f.book(id).authors, QStringList { QStringLiteral("Eva") });
        QCOMPARE(f.book(id).publisher, QStringLiteral("Nueva"));
        // Deshacer después de que el fichero haya cambiado: vale lo que dice ahora.
        f.store->undo();
        QCOMPARE(f.book(id).title, QStringLiteral("Uno v2"));
    }

    void resetGoesBackToTheSources()
    {
        Fixture f;
        const qint64 id = f.add(QStringLiteral("Uno"), QStringLiteral("Ana"));
        const QStringList before = f.dump();
        BookEdit e = titleEdit(QStringLiteral("Mío"));
        e.authors = QStringList { QStringLiteral("Otro") };
        e.language = QStringLiteral("en");
        f.store->editBooks({ id }, e);
        const QStringList corrected = f.dump();
        QCOMPARE(f.store->resetBooks({ id }), 1);
        QCOMPARE(f.dump(), before);
        QCOMPARE(f.store->resetBooks({ id }), 0);
        f.store->undo();
        QCOMPARE(f.dump(), corrected);
    }

    void incompleteDataCanBeConfirmedOrCompleted()
    {
        Fixture f;
        const qint64 a = f.add(BookMetadata(), QStringLiteral("Ferrán, Julio - Niebla.pdf"));
        const qint64 b = f.add(BookMetadata(), QStringLiteral("Faro.pdf"));
        const qint64 c = f.add(BookMetadata(), QStringLiteral("Goleta.pdf"));
        QVERIFY(f.book(a).incomplete && f.book(b).incomplete);
        QCOMPARE(f.titles({}, Maintenance::Incomplete).size(), 3);
        QCOMPARE(f.store->confirmBooks({ a }), 1);
        QVERIFY(!f.book(a).incomplete);
        QCOMPARE(f.store->confirmBooks({ a }), 0);
        // Poner el título no basta si falta el autor.
        f.store->editBooks({ b }, titleEdit(QStringLiteral("El faro")));
        QVERIFY(f.book(b).incomplete);
        BookEdit e;
        e.authors = QStringList { QStringLiteral("Eva Nadal") };
        f.store->editBooks({ b }, e);
        QVERIFY(!f.book(b).incomplete);
        QCOMPARE(f.titles({}, Maintenance::Incomplete).size(), 1);
        // Un reescaneo no los vuelve a marcar.
        f.rescan(a, BookMetadata(), 50);
        f.rescan(b, BookMetadata(), 51);
        f.rescan(c, BookMetadata(), 52);
        QVERIFY(!f.book(a).incomplete && !f.book(b).incomplete && f.book(c).incomplete);
    }

    void duplicatesAreProposed()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 b = f.add(QStringLiteral("FARO, EL"), QStringLiteral("Ferrán, Julio"));
        f.add(QStringLiteral("El faro"), QStringLiteral("Eva Nadal")); // otro autor
        f.add(QStringLiteral("El faro"), QString());                   // sin autor no basta el título
        f.add(QStringLiteral("El faro II"), QStringLiteral("Julio Ferrán"));
        const QList<DuplicateGroup> groups = f.store->duplicateGroups();
        QCOMPARE(groups.size(), 1);
        QCOMPARE(QSet<qint64>(groups[0].workIds.begin(), groups[0].workIds.end()), (QSet<qint64> { a, b }));
        QVERIFY(groups[0].safe);
        QCOMPARE(groups[0].reason, DuplicateReason::SameTitle);
        QCOMPARE(f.titles({}, Maintenance::ProbableDuplicates).size(), 2);
        QVERIFY(f.book(a).duplicates.contains(b) || f.book(b).duplicates.contains(a));
    }

    void identicalFilesAreProposedWhateverTheirTitle()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 b = f.add(QStringLiteral("faro_final2"), QString());
        const qint64 c = f.add(QStringLiteral("Otro"), QStringLiteral("Julio Ferrán"));
        f.store->scalar(QStringLiteral("UPDATE fichero SET huella_completa = 77 WHERE id IN (1, 2)"));
        f.store->scalar(QStringLiteral("UPDATE fichero SET huella_completa = 78 WHERE id = 3"));
        const QList<DuplicateGroup> groups = f.store->duplicateGroups();
        QCOMPARE(groups.size(), 1);
        QCOMPARE(groups[0].reason, DuplicateReason::Identical);
        QVERIFY(groups[0].safe);
        QVERIFY(!groups[0].workIds.contains(c));
        QCOMPARE(f.book(a).duplicates, QList<qint64> { b });
        QCOMPARE(f.titles({}, Maintenance::ExactDuplicates).size(), 2);
    }

    void sameIsbnWithAnotherTitleIsNotSafe()
    {
        Fixture f;
        BookMetadata a = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        BookMetadata b = Fixture::metadata(QStringLiteral("La goleta"), { QStringLiteral("Julio Ferrán") });
        BookMetadata c = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("J. Ferrán") });
        a.isbn = b.isbn = c.isbn = QStringLiteral("9780306406157");
        const qint64 wa = f.add(a), wb = f.add(b), wc = f.add(c);
        const QList<DuplicateGroup> groups = f.store->duplicateGroups();
        QCOMPARE(groups.size(), 2);
        // Mismo ISBN y mismo título: seguro, aunque el autor esté escrito de otra forma.
        QVERIFY(groups[0].safe);
        QCOMPARE(QSet<qint64>(groups[0].workIds.begin(), groups[0].workIds.end()), (QSet<qint64> { wa, wc }));
        QVERIFY(!groups[1].safe);
        QCOMPARE(groups[1].reason, DuplicateReason::SameIsbn);
        QVERIFY(groups[1].workIds.contains(wb));
        QCOMPARE(groups[1].workIds.size(), 2);
    }

    void groupingShowsOneBookWithAllItsFiles()
    {
        Fixture f;
        const qint64 poor = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        BookMetadata m = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        m.description = QStringLiteral("Un faro.");
        m.series = QStringLiteral("Faros");
        m.coverPath = QStringLiteral("portada.jpg");
        const qint64 rich = f.add(m, QStringLiteral("bueno.pdf"));
        const QStringList before = f.dump();
        QCOMPARE(f.store->groupWorks({ { poor, rich } }), 1);
        QCOMPARE(f.titles(QStringLiteral("faro")).size(), 1);
        const BookView b = f.book(rich); // manda el mejor descrito, no el primero
        QCOMPARE(b.files.size(), 2);
        QCOMPARE(b.series, QStringLiteral("Faros"));
        SearchQuery q;
        const SearchResult result = search(*f.store, q);
        QCOMPARE(result.total, 1);
        QCOMPARE(result.rows[0].copies, 2);
        QCOMPARE(result.rows[0].formats, QStringLiteral("pdf, epub"));
        QCOMPARE(f.store->duplicateGroups().size(), 0);
        QCOMPARE(f.titles({}, Maintenance::Grouped).size(), 1);
        // Un reescaneo del fichero pobre no cambia lo que se enseña.
        f.store->updateBook(1, Fixture::file(QStringLiteral("f1.epub"), 7, 99),
            resolveBook(Fixture::metadata(QStringLiteral("faro v2"), { QStringLiteral("Nadie") }), std::nullopt, {},
                QStringLiteral("f1.epub"), [](const QString &) { return false; }));
        QCOMPARE(f.book(rich).title, QStringLiteral("El faro"));
        QCOMPARE(f.book(rich).authors, QStringList { QStringLiteral("Julio Ferrán") });
        f.rescan(poor, {}, 5);
        Q_UNUSED(before)
    }

    void groupingIsReversible()
    {
        Fixture f;
        QList<qint64> ids;
        for (int i = 0; i < 4; ++i)
            ids << f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const QStringList before = f.dump();
        QCOMPARE(f.store->groupWorks({ { ids[0], ids[1] } }), 1);
        const QStringList middle = f.dump();
        QCOMPARE(f.store->groupWorks({ { ids[2], ids[3], ids[0] } }), 1);
        QCOMPARE(f.titles(QStringLiteral("faro")).size(), 1);
        f.store->undo();
        QCOMPARE(f.dump(), middle);
        f.store->undo();
        QCOMPARE(f.dump(), before);
    }

    // En la misma tanda, un libro puede estar en dos grupos.
    void overlappingGroupsInOneGo()
    {
        Fixture f;
        QList<qint64> ids;
        for (int i = 0; i < 4; ++i)
            ids << f.add(QStringLiteral("Libro %1").arg(i), QStringLiteral("Ana"));
        const QStringList before = f.dump();
        f.store->groupWorks({ { ids[0], ids[1] }, { ids[1], ids[2] }, { ids[2], ids[3] } });
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT count(*) FROM obra WHERE visible = 1")).toInt(), 1);
        f.store->undo();
        QCOMPARE(f.dump(), before);
    }

    void groupedBookIsFoundByAnyOfItsTitles()
    {
        Fixture f;
        BookMetadata es = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        BookMetadata en = Fixture::metadata(QStringLiteral("The Lighthouse"), { QStringLiteral("Julio Ferrán") });
        es.isbn = en.isbn = QStringLiteral("9780306406157");
        f.store->groupWorks({ { f.add(es), f.add(en) } });
        QCOMPARE(f.titles(QStringLiteral("lighthouse")).size(), 1);
        QCOMPARE(f.titles(QStringLiteral("faro")).size(), 1);
    }

    void splittingGivesEachItsOwnData()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 b = f.add(QStringLiteral("La goleta"), QStringLiteral("Eva Nadal"));
        const qint64 c = f.add(QStringLiteral("Albatros"), QStringLiteral("Eva Nadal"));
        // Lo corregido antes de agrupar vuelve al separar.
        f.store->editBooks({ c }, titleEdit(QStringLiteral("El albatros")));
        f.store->groupWorks({ { a, b, c } });
        const QStringList grouped = f.dump();
        const qint64 group = f.store->scalar(QStringLiteral("SELECT id FROM obra WHERE visible = 1")).toLongLong();
        QCOMPARE(f.store->splitWork(group), 3);
        QStringList titles = f.titles({});
        titles.sort();
        QCOMPARE(titles, (QStringList { QStringLiteral("El albatros"), QStringLiteral("El faro"), QStringLiteral("La goleta") }));
        // No se vuelven a proponer.
        QCOMPARE(f.store->duplicateGroups().size(), 0);
        f.store->undo();
        QCOMPARE(f.dump(), grouped);
        QCOMPARE(f.store->splitWork(99999), 0);
    }

    void rejectedGroupsAreNotProposedAgain()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 b = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        QCOMPARE(f.store->rejectGroups({ { a, b } }), 1);
        QCOMPARE(f.store->duplicateGroups().size(), 0);
        QVERIFY(f.book(a).duplicates.isEmpty());
        // Uno nuevo igual se propone con uno de ellos, pero no junta los dos rechazados.
        f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const QList<DuplicateGroup> groups = f.store->duplicateGroups();
        QCOMPARE(groups.size(), 1);
        QCOMPARE(groups[0].workIds.size(), 2);
        QVERIFY(!(groups[0].workIds.contains(a) && groups[0].workIds.contains(b)));
        f.store->undo();
        QCOMPARE(f.store->duplicateGroups().first().workIds.size(), 3);
    }

    void mergingAuthors()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Julio Ferrán"));
        const qint64 b = f.add(QStringLiteral("Dos"), QStringLiteral("Jullio Ferrán"));
        const qint64 both = f.add(Fixture::metadata(
            QStringLiteral("Tres"), { QStringLiteral("Jullio Ferrán"), QStringLiteral("Julio Ferrán") }));
        const QStringList before = f.dump();
        const auto id = [&](const char *key) {
            return f.store->scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), { QLatin1String(key) })
                .toLongLong();
        };
        f.store->mergeAuthors(id("julio ferran"), { id("jullio ferran") });
        QCOMPARE(f.book(b).authors, QStringList { QStringLiteral("Julio Ferrán") });
        QCOMPARE(f.book(both).authors, QStringList { QStringLiteral("Julio Ferrán") });
        QCOMPARE(f.store->authors().size(), 1);
        QCOMPARE(f.store->authors().first().books, 3);
        // El alias se queda: un libro nuevo, o un reescaneo, con el nombre malo es del bueno.
        const qint64 later = f.add(QStringLiteral("Cuatro"), QStringLiteral("Jullio Ferrán"));
        QCOMPARE(f.book(later).authors, QStringList { QStringLiteral("Julio Ferrán") });
        QCOMPARE(f.titles(QStringLiteral("jullio")).size(), 4);
        QVERIFY(f.book(a).duplicates.isEmpty());
        f.store->removeCollection(0); // no hay colección 0: solo limpia lo suelto
        Q_UNUSED(before)
    }

    void mergingAuthorsIsReversible()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"), QStringLiteral("Julio Ferrán"));
        f.add(QStringLiteral("Dos"), QStringLiteral("Jullio Ferrán"));
        f.add(QStringLiteral("Tres"), QStringLiteral("J. Ferrán"));
        f.add(Fixture::metadata(QStringLiteral("Cuatro"), { QStringLiteral("Jullio Ferrán"), QStringLiteral("Julio Ferrán") }));
        const QStringList before = f.dump();
        const QList<AuthorInfo> authors = f.store->authors();
        QCOMPARE(authors.size(), 3);
        f.store->mergeAuthors(authors[0].id, { authors[1].id, authors[2].id, authors[0].id, 9999 });
        QCOMPARE(f.store->authors().size(), 1);
        QCOMPARE(f.store->lastChange()->type, ChangeType::MergeAuthors);
        f.store->undo();
        QCOMPARE(f.dump(), before);
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void renamingAnAuthor()
    {
        Fixture f;
        const qint64 book = f.add(QStringLiteral("Uno"), QStringLiteral("Grabiel Ferrán"));
        f.add(QStringLiteral("Dos"), QStringLiteral("Eva Nadal"));
        const QStringList before = f.dump();
        const qint64 id = f.store->scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = 'grabiel ferran'"))
                              .toLongLong();
        QVERIFY_THROWS_EXCEPTION(Error, f.store->renameAuthor(id, QStringLiteral("Nadal, Eva")));
        QVERIFY_THROWS_EXCEPTION(Error, f.store->renameAuthor(id, QStringLiteral(" ")));
        f.store->renameAuthor(id, QStringLiteral("Ferrán, Gabriel"));
        QCOMPARE(f.book(book).authors, QStringList { QStringLiteral("Gabriel Ferrán") });
        QCOMPARE(f.titles(QStringLiteral("gabriel")).size(), 1);
        // El fichero sigue diciendo el nombre malo, y no crea otro autor.
        f.rescan(book, Fixture::metadata(QStringLiteral("Uno"), { QStringLiteral("Grabiel Ferrán") }), 5);
        QCOMPARE(f.book(book).authors, QStringList { QStringLiteral("Gabriel Ferrán") });
        f.store->undo();
        QCOMPARE(f.dump(), before);
    }

    void similarAuthorsAreSuggested()
    {
        const QStringList names { QStringLiteral("Julio Ferrán Soto"), QStringLiteral("Ferrán Soto Julio"),
            QStringLiteral("A. B. Ferrán"), QStringLiteral("Ana B. Ferrán"), QStringLiteral("Ana Belén Ferrán"),
            QStringLiteral("Gabriel Montero Ruiz"), QStringLiteral("Grabiel Montero Ruiz"),
            QStringLiteral("Gabriel Montero Ruis"), QStringLiteral("Eva Nadal"), QStringLiteral("E. Nadal"),
            QStringLiteral("Ana Gil"), QStringLiteral("Ana Gil Pérez"), QStringLiteral("Zenobia"),
            QStringLiteral("Colectivo Faro 1"), QStringLiteral("Colectivo Faro 2") };
        QList<AuthorInfo> authors;
        for (qsizetype i = 0; i < names.size(); ++i)
            authors.append({ i + 1, names[i], names[i], 1 });
        QList<QSet<qint64>> found;
        const QList<QList<qint64>> groups = similarAuthors(authors);
        for (const QList<qint64> &g : groups)
            found.append(QSet<qint64>(g.begin(), g.end()));
        QCOMPARE(found.size(), 3);
        QVERIFY(found.contains(QSet<qint64> { 1, 2 }));
        QVERIFY(found.contains(QSet<qint64> { 3, 4, 5 }));
        QVERIFY(found.contains(QSet<qint64> { 6, 7, 8 }));
    }

    void maintenanceFilters()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("Completo"), { QStringLiteral("Ana") });
        m.coverPath = QStringLiteral("p.jpg");
        f.add(m);
        m.title = QStringLiteral("Sin idioma");
        m.language.clear();
        f.add(m);
        m = Fixture::metadata(QStringLiteral("Sin portada"), { QStringLiteral("Ana") });
        f.add(m);
        f.add(Fixture::metadata(QStringLiteral("Comic"), { QStringLiteral("Ana") }), QStringLiteral("c.cbz"));
        m.contributors.clear();
        m.title = QStringLiteral("Sin autor");
        m.coverPath = QStringLiteral("p.jpg");
        f.add(m, QStringLiteral("sinautor.epub"));
        QCOMPARE(f.titles({}, Maintenance::NoLanguage), QStringList { QStringLiteral("Sin idioma") });
        QCOMPARE(f.titles({}, Maintenance::NoCover), QStringList { QStringLiteral("Sin portada") });
        QCOMPARE(f.titles({}, Maintenance::NoAuthor), QStringList { QStringLiteral("Sin autor") });
        QCOMPARE(f.titles({}, Maintenance::Incomplete), QStringList { QStringLiteral("Sin autor") });
        QCOMPARE(f.titles({}, Maintenance::Corrected).size(), 0);
        BookEdit e;
        e.language = QStringLiteral("fr");
        f.store->editBooks({ 1 }, e);
        QCOMPARE(f.titles({}, Maintenance::Corrected), QStringList { QStringLiteral("Completo") });
    }

    void savedSearches()
    {
        Fixture f;
        f.store->saveSearch(QStringLiteral(" Mis  faros "), QStringLiteral("{\"a\":1}"));
        f.store->saveSearch(QStringLiteral("mis FAROS"), QStringLiteral("{\"a\":2}"));
        f.store->saveSearch(QStringLiteral("Otra"), QStringLiteral("{}"));
        QVERIFY_THROWS_EXCEPTION(Error, f.store->saveSearch(QStringLiteral(" "), QStringLiteral("{}")));
        QList<SavedSearch> list = f.store->savedSearches();
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].name, QStringLiteral("mis FAROS"));
        QCOMPARE(list[0].data, QStringLiteral("{\"a\":2}"));
        f.store->deleteSearch(list[0].id);
        QCOMPARE(f.store->savedSearches().size(), 1);
    }

    void historyIsLimitedAndForgottenWithTheCollection()
    {
        Fixture f;
        const qint64 id = f.add(QStringLiteral("Uno"), QStringLiteral("Ana"));
        for (int i = 0; i < 130; ++i)
            f.store->editBooks({ id }, titleEdit(QStringLiteral("T%1").arg(i)));
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT count(*) FROM historial")).toInt(), 100);
        int undone = 0;
        while (f.store->undo())
            ++undone;
        QCOMPARE(undone, 100);
        QCOMPARE(f.book(id).title, QStringLiteral("T29"));
        f.store->editBooks({ id }, titleEdit(QStringLiteral("Otro")));
        f.store->removeCollection(f.collection.id);
        QVERIFY(!f.store->undo().has_value());
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // Operaciones al azar, unas sobre otras, y deshacerlas todas: cada paso tiene que dejar el
    // catálogo exactamente como estaba.
    void everythingCanBeUndone_data()
    {
        QTest::addColumn<quint32>("seed");
        // Con LIBROS_SEMILLAS se prueban más, para cuando se cambia algo de aquí.
        const int seeds = std::max(12, qEnvironmentVariableIntValue("LIBROS_SEMILLAS"));
        for (quint32 seed = 1; seed <= quint32(seeds); ++seed)
            QTest::newRow(qPrintable(QString::number(seed))) << seed * 7919;
    }

    void everythingCanBeUndone()
    {
        QFETCH(quint32, seed);
        const auto next = [&](int limit) {
            seed = seed * 1664525 + 1013904223;
            return int((seed >> 8) % quint32(limit));
        };
        Fixture f;
        const QStringList names { QStringLiteral("Julio Ferrán"), QStringLiteral("Eva Nadal"), QStringLiteral("Ana Gil"),
            QStringLiteral("J. Ferrán"), QStringLiteral("Zenobia") };
        for (int i = 0; i < 25; ++i) {
            BookMetadata m = Fixture::metadata(QStringLiteral("Título %1").arg(next(9)), { names[next(5)] });
            if (next(3) == 0)
                m.contributors.append({ names[next(5)], {}, next(2) ? Role::Author : Role::Translator });
            if (next(2)) {
                m.series = QStringLiteral("Serie %1").arg(next(3));
                m.seriesIndex = next(5);
            }
            if (next(3) == 0)
                m.isbn = QStringLiteral("978030640615%1").arg(next(10));
            if (next(2))
                m.tags = { QStringLiteral("E%1").arg(next(4)), QStringLiteral("F%1").arg(next(4)) };
            if (next(4) == 0)
                m = BookMetadata();
            f.add(m, QStringLiteral("%1 - Libro %2.%3").arg(names[next(5)]).arg(i).arg(next(2) ? QLatin1String("epub") : QLatin1String("pdf")));
        }
        f.store->scalar(QStringLiteral("UPDATE fichero SET huella_completa = id / 5"));

        QList<QStringList> states;
        const auto work = [&] { return qint64(1 + next(25)); };
        for (int step = 0; step < 80; ++step) {
            const QStringList before = f.dump();
            const std::optional<Change> last = f.store->lastChange();
            try {
            switch (next(9)) {
            case 0:
            case 1: {
                BookEdit e;
                if (next(2))
                    e.title = QStringLiteral("Nuevo %1").arg(next(5));
                if (next(2))
                    e.authors = QStringList { names[next(5)], QStringLiteral("Autor %1").arg(next(4)) };
                if (next(2))
                    e.series = next(2) ? QStringLiteral("Serie %1").arg(next(5)) : QString();
                if (next(2))
                    e.seriesIndex = next(2) ? std::optional<double>(next(9)) : std::nullopt;
                if (next(2))
                    e.tags = QStringList { QStringLiteral("G%1").arg(next(4)) };
                else
                    e.addTags = { QStringLiteral("E%1").arg(next(4)) };
                if (next(2))
                    e.language = QStringLiteral("l%1").arg(next(3));
                if (next(2))
                    e.date = QStringLiteral("19%1").arg(10 + next(80));
                if (next(2))
                    e.description = QStringLiteral("D%1").arg(next(4));
                f.store->editBooks({ work(), work(), work() }, e);
                break;
            }
            case 2:
                f.store->confirmBooks({ work(), work(), work(), work() });
                break;
            case 3:
                f.store->resetBooks({ work(), work(), work() });
                break;
            case 4:
                f.store->groupWorks({ { work(), work(), work() }, { work(), work() } });
                break;
            case 5:
                f.store->splitWork(work());
                break;
            case 6:
                f.store->rejectGroups({ { work(), work(), work() } });
                break;
            case 7: {
                const QList<AuthorInfo> authors = f.store->authors();
                // No siempre, o acabarían siendo todos el mismo.
                if (authors.size() > 3)
                    f.store->mergeAuthors(authors[next(int(authors.size()))].id,
                        { authors[next(int(authors.size()))].id, authors[next(int(authors.size()))].id });
                break;
            }
            case 8: {
                const QList<AuthorInfo> authors = f.store->authors();
                f.store->renameAuthor(
                    authors[next(int(authors.size()))].id, QStringLiteral("Renombrado Autor %1").arg(step));
                break;
            }
            }
            } catch (const Error &e) {
                QFAIL(qPrintable(QStringLiteral("paso %1: %2").arg(step).arg(e.details())));
            }
            const std::optional<Change> now = f.store->lastChange();
            // Si no ha apuntado nada, no puede haber cambiado nada.
            if (now && (!last || now->id != last->id))
                states.append(before);
            else
                QCOMPARE(f.dump(), before);
        }
        QVERIFY(f.store->integrityProblems().isEmpty());
        QVERIFY(states.size() > 20);
        while (!states.isEmpty()) {
            const QStringList expected = states.takeLast();
            std::optional<Change> change;
            try {
                change = f.store->undo();
            } catch (const Error &e) {
                QFAIL(qPrintable(e.details()));
            }
            QVERIFY(change.has_value());
            const QStringList actual = f.dump();
            for (qsizetype i = 0; i < expected.size(); ++i) {
                // De lo que no coincide, solo las filas distintas.
                const QStringList now = actual[i].split(QLatin1Char('\n'));
                const QStringList was = expected[i].split(QLatin1Char('\n'));
                for (const QString &row : now) {
                    if (!was.contains(row))
                        qWarning().noquote() << states.size() << "al deshacer" << int(change->type) << "sobra" << row;
                }
                for (const QString &row : was) {
                    if (!now.contains(row))
                        qWarning().noquote() << states.size() << "al deshacer" << int(change->type) << "falta" << row;
                }
            }
            QCOMPARE(actual, expected);
        }
        QVERIFY(!f.store->undo().has_value());
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // De la versión 1 del esquema a la actual, con datos.
    void migrationFromVersionOne()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("c.sqlite"));
        {
            auto store = Store::open(path, { builtInMigrations().first() });
            for (const char *sql : {
                     "INSERT INTO coleccion (id, nombre, nombre_clave, raiz, raiz_clave, creada) "
                     "VALUES (1, 'C', 'c', '/c', '/c/', '2026')",
                     "INSERT INTO serie (id, nombre, clave) VALUES (1, 'S', 's')",
                     "INSERT INTO obra (id, titulo, titulo_orden, incorporada, serie, serie_orden, posicion_serie) "
                     "VALUES (1, 'Uno', 'uno', '2026', 1, 's', 4), (2, 'Dos', 'dos', '2026', NULL, NULL, 1)",
                     "INSERT INTO edicion (id, obra) VALUES (1, 1), (2, 2)",
                     "INSERT INTO fichero (id, coleccion, ruta, ruta_clave, formato, tamano, modificado, edicion, "
                     "estado, version_lector) VALUES (1, 1, 'a.epub', 'a.epub', 'epub', 1, 1, 1, 'presente', 1), "
                     "(2, 1, 'b.epub', 'b.epub', 'epub', 1, 1, 2, 'presente', 1)",
                     "INSERT INTO indice_metadatos (rowid, titulo) VALUES (1, 'uno'), (2, 'dos')",
                 })
                store->scalar(QString::fromUtf8(sql));
        }
        auto store = Store::open(path);
        QCOMPARE(store->schemaVersion(), 2);
        QVERIFY(QFile::exists(path + QStringLiteral(".copia-v1")));
        QCOMPARE(store->book(1)->seriesIndex, std::optional(4.0));
        QVERIFY(!store->book(2)->seriesIndex.has_value()); // un número sin serie no dice nada
        QCOMPARE(search(*store, { QStringLiteral("uno") }).total, 1);
        QCOMPARE(store->editBooks({ 1 }, titleEdit(QStringLiteral("Otro"))), 1);
        QCOMPARE(store->groupWorks({ { 1, 2 } }), 1);
        QVERIFY(store->undo().has_value());
        QVERIFY(store->integrityProblems().isEmpty());
        QStringList open = Store::open(path)->integrityProblems();
        QVERIFY(open.isEmpty());
    }

    // La ventana y la línea de órdenes a la vez, recién actualizadas, con un catálogo antiguo.
    void severalMigrateAtOnce()
    {
        for (int round = 0; round < 3; ++round) {
            QTemporaryDir dir;
            const QString path = dir.filePath(QStringLiteral("c.sqlite"));
            {
                auto old = Store::open(path, { builtInMigrations().first() });
                old->scalar(QStringLiteral("INSERT INTO etiqueta (nombre, clave) VALUES ('señal', 'senal')"));
            }
            std::vector<std::thread> threads;
            std::mutex mutex;
            QStringList errors;
            for (int i = 0; i < 6; ++i) {
                threads.emplace_back([&] {
                    try {
                        const auto store = Store::open(path);
                        if (store->schemaVersion() != builtInMigrations().last().version)
                            throw Error(QStringLiteral("sin migrar"));
                    } catch (const Error &e) {
                        const std::lock_guard lock(mutex);
                        errors << e.message() + QLatin1Char(' ') + e.details();
                    }
                });
            }
            for (std::thread &t : threads)
                t.join();
            QVERIFY2(errors.isEmpty(), qPrintable(errors.join(QLatin1Char('\n'))));
            // La copia es de antes de migrar, y está entera.
            auto copy = Store::open(path + QStringLiteral(".copia-v1"), { builtInMigrations().first() });
            QCOMPARE(copy->schemaVersion(), 1);
            QCOMPARE(copy->scalar(QStringLiteral("SELECT nombre FROM etiqueta")).toString(), QStringLiteral("señal"));
            QVERIFY(copy->integrityProblems().isEmpty());
        }
    }

    // Con muchos libros, agrupar y proponer no se disparan.
    void bulkIsFast()
    {
        Fixture f;
        {
            Store::Transaction t(*f.store);
            for (int i = 0; i < 6000; ++i)
                f.add(QStringLiteral("Libro %1").arg(i / 3), QStringLiteral("Ana Gil"));
            t.commit();
        }
        QElapsedTimer timer;
        timer.start();
        const QList<DuplicateGroup> groups = f.store->duplicateGroups();
        QCOMPARE(groups.size(), 2000);
        QVERIFY2(timer.elapsed() < 2000, qPrintable(QString::number(timer.elapsed())));
        QList<QList<qint64>> ids;
        for (const DuplicateGroup &g : groups)
            ids << g.workIds;
        timer.restart();
        QCOMPARE(f.store->groupWorks(ids), 2000);
        QCOMPARE(f.titles({}).size(), 200);
        f.store->undo();
        QVERIFY2(timer.elapsed() < 30000, qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(f.store->duplicateGroups().size(), 2000);
    }
};

QTEST_GUILESS_MAIN(TestEdit)
#include "tst_edit.moc"
