// Correcciones, agrupación, autores y deshacer.

#include "TimeLimit.hpp"
#include "libros/Errors.hpp"
#include "libros/Resolve.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QJsonObject>
#include <QTest>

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

    // Como si los ficheros que se quitaron volvieran todos de la papelera, o fueran otra vez a ella.
    std::optional<Change> undo(qint64 id = 0)
    {
        QSet<qint64> restored;
        const std::optional<Change> last = store->lastChange();
        const QList<DiscardedFile> gone = store->discardedIn(last ? last->id : 0);
        for (const DiscardedFile &file : gone)
            restored << file.file;
        return store->undo(id, restored);
    }

    std::optional<Change> redo(qint64 id)
    {
        QList<Discarded> again;
        const QList<Discard> discards = store->discardsToRedo(id);
        for (const Discard &discard : discards)
            again.append({ discard, QStringLiteral("papelera/%1").arg(discard.file) });
        return store->redo(id, again);
    }

    // Como si al escanear no se hubiera podido leer bien. `unreadable`: nada.
    void spoil(qint64 file, IssueType type, bool unreadable)
    {
        Issue issue;
        issue.collectionId = collection.id;
        issue.fileId = file;
        issue.path = store->knownFile(file)->path;
        issue.type = type;
        issue.details = QStringLiteral("detalle %1").arg(file);
        store->addIssue(issue);
        if (unreadable)
            store->scalar(QStringLiteral("UPDATE fichero SET estado = 'ilegible' WHERE id = ?"), { file });
    }

    qint64 fileOf(qint64 work)
    {
        return store
            ->scalar(
                QStringLiteral("SELECT min(f.id) FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE e.obra = ?"),
                { work })
            .toLongLong();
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
        table("serie", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(id, nombre) AS r FROM serie "
                       "WHERE id IN (SELECT serie FROM obra) ORDER BY id)");
        table("etiqueta", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(id, nombre) AS r FROM etiqueta "
                          "WHERE id IN (SELECT etiqueta FROM obra_etiqueta) ORDER BY id)");
        table("distinto_grupo", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(grupo, obra) AS r "
                                "FROM distinto_grupo ORDER BY grupo, obra)");
        table("busqueda", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(id, nombre, datos) AS r "
                          "FROM busqueda_guardada ORDER BY id)");
        table("fichero", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(id, edicion, ruta, estado, "
                         "reintentar) AS r FROM fichero ORDER BY id)");
        table("incidencia", "SELECT group_concat(r, char(10)) FROM (SELECT json_array(coleccion, fichero, ruta, tipo, "
                            "detalle, fecha) AS r FROM incidencia ORDER BY fichero)");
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
    // Las operaciones, mezcladas con reescaneos y altas: al deshacerlas todas, el catálogo es el mismo
    // que si solo se hubieran hecho los reescaneos.
    void undoingKeepsWhatWasRescanned_data()
    {
        QTest::addColumn<quint32>("seed");
        QTest::addColumn<int>("mode");
        const int seeds = std::max(6, qEnvironmentVariableIntValue("LIBROS_SEMILLAS") / 5);
        for (quint32 i = 1; i <= quint32(seeds); ++i) {
            QTest::addRow("corregir %u", i) << i * 7919 << 0;
            QTest::addRow("agrupar %u", i) << i * 7919 << 1;
            QTest::addRow("autores %u", i) << i * 7919 << 2;
        }
    }

    void undoingKeepsWhatWasRescanned()
    {
        QFETCH(quint32, seed);
        QFETCH(int, mode);
        const auto next = [&](int limit) {
            seed = seed * 1664525 + 1013904223;
            return int((seed >> 8) % quint32(limit));
        };
        Fixture f, control;
        const QStringList names { QStringLiteral("Julio Ferrán"), QStringLiteral("Eva Nadal"), QStringLiteral("Ana Gil"),
            QStringLiteral("J. Ferrán"), QStringLiteral("Zenobia Ruiz") };
        const auto any = [&] {
            BookMetadata m = Fixture::metadata(QStringLiteral("Título %1").arg(next(9)), { names[next(5)] });
            if (next(3) == 0)
                m.contributors.append({ names[next(5)], {}, next(2) ? Role::Author : Role::Translator });
            if (next(2)) {
                m.series = QStringLiteral("Serie %1").arg(next(3));
                m.seriesIndex = next(5);
            }
            if (next(2))
                m.tags = { QStringLiteral("E%1").arg(next(4)), QStringLiteral("F%1").arg(next(4)) };
            if (next(2))
                m.date = QStringLiteral("19%1").arg(10 + next(80));
            if (next(2))
                m.description = QStringLiteral("d%1").arg(next(9));
            return m;
        };
        int books = 0;
        qint64 mtime = 100;
        const auto addOne = [&] {
            const BookMetadata m = any();
            f.add(m);
            control.add(m);
            ++books;
        };
        for (int i = 0; i < 8; ++i)
            addOne();
        const auto work = [&] { return qint64(1 + next(books)); };
        for (int step = 0; step < 25; ++step) {
            switch (next(mode == 0 ? 7 : mode == 1 ? 10 : 9)) {
            case 0:
            case 1: {
                BookEdit e;
                if (next(2))
                    e.title = QStringLiteral("Nuevo %1").arg(next(5));
                if (next(2))
                    e.authors = QStringList { names[next(5)], QStringLiteral("Autor N%1").arg(next(4)) };
                if (next(2))
                    e.series = next(2) ? QStringLiteral("Serie %1").arg(next(5)) : QString();
                if (next(2))
                    e.tags = QStringList { QStringLiteral("G%1").arg(next(4)) };
                f.store->editBooks({ work(), work() }, e);
                break;
            }
            case 2:
                f.store->confirmBooks({ work(), work() });
                break;
            case 3:
                f.store->resetBooks({ work(), work() });
                break;
            case 4:
            case 5: {
                const qint64 file = work();
                const BookMetadata m = any();
                ++mtime;
                for (Fixture *one : { &f, &control }) {
                    const QString path = one->store->knownFile(file)->path;
                    one->store->updateBook(file, Fixture::file(path, quint64(mtime), mtime),
                        resolveBook(m, std::nullopt, {}, path, [](const QString &) { return false; }));
                }
                break;
            }
            case 6:
                addOne();
                break;
            case 7:
                if (mode == 1) {
                    f.store->groupWorks({ { work(), work(), work() } });
                } else {
                    const QList<AuthorInfo> authors = f.store->authors();
                    if (authors.size() > 2)
                        f.store->mergeAuthors(authors[next(int(authors.size()))].id, { authors[next(int(authors.size()))].id },
                            next(2) ? QString() : QStringLiteral("Otro Nombre %1").arg(QChar(QLatin1Char(char('A' + step)))));
                }
                break;
            case 8:
                if (mode == 1) {
                    f.store->splitWork(work());
                } else {
                    const QList<AuthorInfo> authors = f.store->authors();
                    f.store->renameAuthor(authors[next(int(authors.size()))].id,
                        names[next(2)] + QStringLiteral(" %1").arg(QChar(QLatin1Char(char('A' + step)))));
                }
                break;
            case 9:
                f.store->rejectGroups({ { work(), work() } });
                break;
            }
        }
        while (f.store->undo()) { }
        for (int id = 1; id <= books; ++id) {
            const auto view = [&](Fixture &x) {
                const BookView b = x.book(id);
                // El orden de las etiquetas en el índice es el de sus números: da igual.
                QStringList tags = x.store->scalar(QStringLiteral("SELECT etiquetas FROM indice_metadatos WHERE rowid = ?"), { id })
                                       .toString().split(QLatin1Char(' '));
                tags.sort();
                return QStringList { tags.join(QLatin1Char(' ')), b.title, b.authors.join(QLatin1Char('&')), b.series, QString::number(b.seriesIndex.value_or(-1)),
                    b.date, b.description, b.tags.join(QLatin1Char('&')), QString::number(b.incomplete), b.corrected.join(QLatin1Char('&')),
                    x.store->scalar(QStringLiteral("SELECT titulo_orden || '|' || autor_orden || '|' || coalesce(serie_orden, '') || '|' || "
                                                   "fecha_orden || '|' || visible FROM obra WHERE id = ?"), { id }).toString(),
                    x.store->scalar(QStringLiteral("SELECT titulo || '|' || autores || '|' || serie FROM indice_metadatos "
                                                   "WHERE rowid = ?"), { id }).toString() };
            };
            QCOMPARE(view(f), view(control));
        }
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void undoGroupAfterRescan()
    {
        Fixture f;
        BookMetadata rich = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        rich.description = QStringLiteral("d");
        const qint64 t = f.add(rich);
        const qint64 x = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        f.store->groupWorks({ { t, x } });
        f.store->updateBook(2, Fixture::file(QStringLiteral("f2.epub"), 7, 99),
            resolveBook(Fixture::metadata(QStringLiteral("La goleta"), { QStringLiteral("Eva Nadal") }), std::nullopt, {},
                QStringLiteral("f2.epub"), [](const QString &) { return false; }));
        f.store->undo();
        QCOMPARE(f.book(x).title, QStringLiteral("La goleta"));
        QCOMPARE(f.titles(QStringLiteral("nadal")), QStringList { QStringLiteral("La goleta") });
        QCOMPARE(f.book(t).title, QStringLiteral("El faro"));
    }

    void undoAuthorsAfterNewBooks()
    {
        Fixture f;
        const auto author = [&](const char *key) {
            return f.store->scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), { QLatin1String(key) }).toLongLong();
        };
        f.add(QStringLiteral("Uno"), QStringLiteral("Juan Pérez Gil"));
        const qint64 b = f.add(QStringLiteral("Dos"), QStringLiteral("Juan Pérez Gin"));
        QVERIFY(f.store->mergeAuthors(author("juan perez gil"), { author("juan perez gin") }));
        const qint64 c = f.add(QStringLiteral("Tres"), QStringLiteral("Juan Pérez Gin"));
        f.store->undo();
        QCOMPARE(f.book(c).authors, QStringList { QStringLiteral("Juan Pérez Gin") });
        // El fichero pasa a decir el otro autor, o los dos.
        QVERIFY(f.store->mergeAuthors(author("juan perez gil"), { author("juan perez gin") }));
        f.rescan(b, Fixture::metadata(QStringLiteral("Dos"), { QStringLiteral("Juan Pérez Gil"), QStringLiteral("Juan Pérez Gin") }), 777);
        f.store->undo();
        QCOMPARE(f.book(b).authors, (QStringList { QStringLiteral("Juan Pérez Gil"), QStringLiteral("Juan Pérez Gin") }));
        // Y al cambiar el nombre.
        const qint64 d = f.add(QStringLiteral("Cuatro"), QStringLiteral("Eva Nadal"));
        QVERIFY(f.store->renameAuthor(author("eva nadal"), QStringLiteral("Ana Gil")));
        const qint64 e = f.add(QStringLiteral("Cinco"), QStringLiteral("Ana Gil"));
        f.store->undo();
        QCOMPARE(f.book(d).authors, QStringList { QStringLiteral("Eva Nadal") });
        QCOMPARE(f.book(e).authors, QStringList { QStringLiteral("Ana Gil") });
    }

    // Cambiar solo tildes o mayúsculas también es corregir.
    void accentsOnly()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("Uno"), { QStringLiteral("julio ferran") });
        m.series = QStringLiteral("FAROS DEL SUR");
        m.tags = { QStringLiteral("novela historica") };
        const qint64 id = f.add(m);
        const qint64 other = f.add(QStringLiteral("Dos"), QStringLiteral("julio ferran"));
        const QStringList before = f.dump();
        BookEdit e;
        e.authors = QStringList { QStringLiteral("Julio Ferrán") };
        e.series = QStringLiteral("Faros del Sur");
        e.tags = QStringList { QStringLiteral("Novela histórica") };
        QCOMPARE(f.store->editBooks({ id }, e), 1);
        QCOMPARE(f.book(id).authors, QStringList { QStringLiteral("Julio Ferrán") });
        QCOMPARE(f.book(other).authors, QStringList { QStringLiteral("Julio Ferrán") });
        QCOMPARE(f.book(id).series, QStringLiteral("Faros del Sur"));
        QCOMPARE(f.book(id).tags, QStringList { QStringLiteral("Novela histórica") });
        // Un reescaneo no lo pisa.
        f.rescan(id, m, 99);
        QCOMPARE(f.book(id).tags, QStringList { QStringLiteral("Novela histórica") });
        QCOMPARE(f.book(id).authors, QStringList { QStringLiteral("Julio Ferrán") });
        // Repetirlo no es cambiar nada.
        QCOMPARE(f.store->editBooks({ id }, e), 0);
        f.rescan(id, m, 5);
        f.store->undo();
        QCOMPARE(f.dump(), before);
        // Lo que se creó con una errata, y se deshizo, no se queda para siempre.
        BookEdit wrong;
        wrong.series = QStringLiteral("la CIUDAD");
        f.store->editBooks({ id }, wrong);
        f.store->undo();
        wrong.series = QStringLiteral("La ciudad");
        f.store->editBooks({ id }, wrong);
        QCOMPARE(f.book(id).series, QStringLiteral("La ciudad"));
    }

    // Lo que se dijo de dos libros sigue valiendo si uno se agrupa con otro.
    void rejectionsSurviveGrouping()
    {
        Fixture f;
        const qint64 x = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 w = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        f.store->rejectGroups({ { x, w } });
        BookMetadata rich = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        rich.description = QStringLiteral("d");
        f.add(rich);
        for (int i = 0; i < 3; ++i) {
            QList<QList<qint64>> ids;
            for (const DuplicateGroup &group : f.store->duplicateGroups())
                ids << group.workIds;
            f.store->groupWorks(ids);
        }
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT count(*) FROM obra WHERE visible = 1")).toInt(), 2);
        // Tampoco los propone la ficha.
        const qint64 live = f.store->scalar(QStringLiteral("SELECT min(id) FROM obra WHERE visible = 1 AND id <> ?"), { w }).toLongLong();
        QVERIFY(!f.book(w).duplicates.contains(live));
    }

    // De muchos a la vez, no se apuntan todas las parejas.
    void rejectingAndSplittingManyIsFast()
    {
        Fixture f;
        QList<qint64> ids;
        {
            Store::Transaction transaction(*f.store);
            for (int i = 0; i < 1500; ++i)
                ids << f.add(QStringLiteral("Léeme"), QStringLiteral("Eva Nadal"));
            transaction.commit();
        }
        const QStringList before = f.dump();
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(f.store->rejectGroups({ ids }), 1);
        QCOMPARE(f.store->duplicateGroups().size(), 0);
        QCOMPARE(f.store->rejectGroups({ ids }), 0); // ya estaba dicho
        QVERIFY2(timer.elapsed() < allowed(2000), qPrintable(QString::number(timer.elapsed())));
        f.store->undo();
        QCOMPARE(f.dump(), before);
        QCOMPARE(f.store->duplicateGroups().size(), 1);
        QCOMPARE(f.store->groupWorks({ ids }), 1);
        timer.start();
        QCOMPARE(f.store->splitWork(ids.first()), 1500);
        QCOMPARE(f.store->duplicateGroups().size(), 0);
        QVERIFY2(timer.elapsed() < allowed(8000), qPrintable(QString::number(timer.elapsed())));
    }

    // Al quitar una colección, los libros que estaban agrupados con los suyos vuelven a ser los que eran.
    void removingACollectionUngroups()
    {
        Fixture f;
        QDir(f.dir.path()).mkpath(QStringLiteral("otra"));
        const Collection first = f.collection;
        const Collection second = f.store->addCollection(QStringLiteral("B"), f.dir.filePath(QStringLiteral("otra")));
        BookMetadata rich = Fixture::metadata(QStringLiteral("The Lighthouse"), { QStringLiteral("Julio Ferrán") });
        rich.description = QStringLiteral("d");
        rich.publisher = QStringLiteral("Editorial Inventada");
        rich.isbn = QStringLiteral("9780306406157");
        rich.date = QStringLiteral("2019");
        rich.coverPath = QStringLiteral("c");
        f.collection = second;
        const qint64 t = f.add(rich, QStringLiteral("b1.epub"));
        f.collection = first;
        const qint64 x = f.add(QStringLiteral("El faro"), QStringLiteral("Ana Gil"));
        f.store->editBooks({ x }, titleEdit(QStringLiteral("El faro corregido")));
        f.store->editBooks({ t }, titleEdit(QStringLiteral("The Lighthouse!")));
        f.store->groupWorks({ { t, x } });
        f.store->removeCollection(second.id);
        QCOMPARE(f.titles({}), QStringList { QStringLiteral("El faro corregido") });
        QCOMPARE(f.book(x).authors, QStringList { QStringLiteral("Ana Gil") });
        QCOMPARE(f.titles(QStringLiteral("inventada")), QStringList());
        QCOMPARE(f.titles(QStringLiteral("9780306406157")), QStringList());
        SearchQuery q;
        q.filter.yearFrom = q.filter.yearTo = 2019;
        QCOMPARE(search(*f.store, q).total, 0);
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT count(*) FROM obra")).toInt(), 1);
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void secondaryDateCounts()
    {
        Fixture f;
        BookMetadata rich = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        rich.description = QStringLiteral("d");
        rich.date = QStringLiteral("1980");
        const qint64 t = f.add(rich);
        const qint64 x = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        f.store->groupWorks({ { t, x } });
        BookMetadata second = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        second.date = QStringLiteral("1999");
        f.store->updateBook(2, Fixture::file(QStringLiteral("f2.epub"), 7, 99),
            resolveBook(second, std::nullopt, {}, QStringLiteral("f2.epub"), [](const QString &) { return false; }));
        SearchQuery q;
        q.filter.yearFrom = q.filter.yearTo = 1999;
        QCOMPARE(search(*f.store, q).total, 1);
    }

    void languageChangesTheSort()
    {
        Fixture f;
        const BookMetadata m = Fixture::metadata(QStringLiteral("The Lighthouse"), { QStringLiteral("Ana") });
        const qint64 id = f.add(m);
        const auto sort = [&] { return f.store->scalar(QStringLiteral("SELECT titulo_orden FROM obra WHERE id = ?"), { id }).toString(); };
        const QString before = sort();
        BookEdit e;
        e.language = QStringLiteral("en");
        f.store->editBooks({ id }, e);
        QCOMPARE(sort(), QStringLiteral("lighthouse"));
        f.rescan(id, m, 99); // el fichero sigue diciendo que está en español
        QCOMPARE(sort(), QStringLiteral("lighthouse"));
        f.store->undo();
        QCOMPARE(sort(), before);
        e.title = QStringLiteral("The Faro");
        f.store->editBooks({ id }, e);
        QCOMPARE(sort(), QStringLiteral("faro"));
    }

    void authorsAreSortedByTheirOwnName()
    {
        Fixture f;
        BookMetadata a = Fixture::metadata(QStringLiteral("Azul"), {});
        a.contributors.append({ QStringLiteral("Tadeo Abelga Rinzal"), QStringLiteral("Abelga Rinzal, Tadeo"), Role::Author });
        f.add(a);
        f.add(QStringLiteral("En medio"), QStringLiteral("Eva Casas"));
        const qint64 b = f.add(QStringLiteral("Blanco"), QStringLiteral("Tadeo Abelga Rinzal"));
        SearchQuery q;
        q.order = SortOrder::Author;
        QStringList titles;
        const SearchResult found = search(*f.store, q);
        for (const SearchRow &row : found.rows)
            titles << row.title;
        QCOMPARE(titles, (QStringList { QStringLiteral("Azul"), QStringLiteral("Blanco"), QStringLiteral("En medio") }));
        // Con el nombre cambiado, releer el fichero no lo mueve de sitio.
        const qint64 author = f.book(b).people.first().id;
        QVERIFY(f.store->renameAuthor(author, QStringLiteral("Zoilo Zárate")));
        f.rescan(b, Fixture::metadata(QStringLiteral("Blanco"), { QStringLiteral("Tadeo Abelga Rinzal") }), 9);
        QCOMPARE(f.store->scalar(QStringLiteral("SELECT autor_orden FROM obra WHERE id = ?"), { b }).toString(), QStringLiteral("zarate zoilo"));
    }

    // Los autores que quedaron sin libros, de algo deshecho, no estorban.
    void renameToTheNameOfNobody()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Grabiel Ferrán"));
        BookEdit e;
        e.authors = QStringList { QStringLiteral("Gabriel Ferrán") };
        f.store->editBooks({ a }, e);
        f.store->undo();
        const QStringList before = f.dump();
        QVERIFY(f.store->renameAuthor(f.book(a).people.first().id, QStringLiteral("Gabriel Ferrán")));
        QCOMPARE(f.book(a).authors, QStringList { QStringLiteral("Gabriel Ferrán") });
        // Un libro nuevo con cualquiera de los dos nombres es suyo.
        const qint64 b = f.add(QStringLiteral("Dos"), QStringLiteral("Gabriel Ferrán"));
        QCOMPARE(f.book(b).people.first().id, f.book(a).people.first().id);
        f.store->scalar(QStringLiteral("DELETE FROM fichero WHERE id = 2"));
        f.store->scalar(QStringLiteral("DELETE FROM obra WHERE id = ?"), { b });
        f.store->undo();
        QCOMPARE(f.dump(), before);
    }

    // Unir y poner otro nombre es una sola operación.
    void mergeWithANewNameIsOneOperation()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"), QStringLiteral("J. Ferrán"));
        f.add(QStringLiteral("Dos"), QStringLiteral("Julio Ferrán"));
        const QStringList before = f.dump();
        const QList<AuthorInfo> authors = f.store->authors();
        QVERIFY(f.store->mergeAuthors(authors[0].id, { authors[1].id }, QStringLiteral("Julio Ferrán Ruiz")));
        QCOMPARE(f.store->authors().size(), 1);
        QCOMPARE(f.store->authors().first().name, QStringLiteral("Julio Ferrán Ruiz"));
        f.store->undo();
        QCOMPARE(f.dump(), before);
        // Si el nombre es de otro, no se hace nada.
        f.add(QStringLiteral("Tres"), QStringLiteral("Eva Nadal"));
        const QStringList three = f.dump();
        bool refused = false;
        try {
            f.store->mergeAuthors(authors[0].id, { authors[1].id }, QStringLiteral("Eva Nadal"));
        } catch (const Error &) {
            refused = true;
        }
        QVERIFY(refused);
        QCOMPARE(f.dump(), three);
        // Lo que no cambia nada, ni se apunta ni se anuncia.
        const qint64 eva = f.store->scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = 'eva nadal'")).toLongLong();
        QVERIFY(!f.store->renameAuthor(eva, QStringLiteral("Nadal, Eva")));
        QVERIFY(!f.store->mergeAuthors(eva, { eva }));
    }

    void mergedAuthorsKeepTheFirstPlace()
    {
        Fixture f;
        const BookMetadata m = Fixture::metadata(QStringLiteral("Uno"),
            { QStringLiteral("Ana Malo"), QStringLiteral("Eva Nadal"), QStringLiteral("Ana Bueno") });
        const qint64 w = f.add(m);
        const QStringList before = f.dump();
        const auto author = [&](const char *key) {
            return f.store->scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), { QLatin1String(key) }).toLongLong();
        };
        f.store->mergeAuthors(author("ana bueno"), { author("ana malo") });
        const QStringList expected { QStringLiteral("Ana Bueno"), QStringLiteral("Eva Nadal") };
        QCOMPARE(f.book(w).authors, expected);
        f.store->undo();
        QCOMPARE(f.dump(), before);
    }

    // Se deshace lo que se ve, y no otra cosa.
    void undoOfAnother()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Eva Nadal"));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Dos")));
        const qint64 first = f.store->lastChange()->id;
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Tres")));
        QVERIFY(!f.store->undo(first));
        QCOMPARE(f.book(a).title, QStringLiteral("Tres"));
        QVERIFY(f.store->undo(f.store->lastChange()->id));
        QCOMPARE(f.book(a).title, QStringLiteral("Dos"));
    }

    void everythingCanBeUndone_data()
    {
        QTest::addColumn<quint32>("seed");
        // Con LIBROS_SEMILLAS se prueban más, para cuando se cambia algo de aquí.
        const int seeds = std::max(12, qEnvironmentVariableIntValue("LIBROS_SEMILLAS"));
        for (quint32 seed = 1; seed <= quint32(seeds); ++seed)
            QTest::newRow(qPrintable(QString::number(seed))) << seed * 7919;
    }

    // Una búsqueda guardada se sigue refiriendo a lo mismo, aunque cambie de nombre o de número; y si ya no
    // está, se dice.
    void savedSearchesFollowWhatTheyNamed()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Julio Ferrán"));
        f.add(QStringLiteral("Dos"), QStringLiteral("Eva Nadal"));
        BookEdit e;
        e.addTags = { QStringLiteral("Mar") };
        e.series = QStringLiteral("Faros");
        f.store->editBooks({ a }, e);
        const BookView book = f.book(a);
        const QJsonObject saved {
            { QStringLiteral("texto"), QStringLiteral("x") },
            { QStringLiteral("autor"), QJsonObject { { QStringLiteral("id"), book.people.first().id }, { QStringLiteral("nombre"), QStringLiteral("Julio Ferrán") } } },
            { QStringLiteral("serie"), QJsonObject { { QStringLiteral("id"), *book.seriesId }, { QStringLiteral("nombre"), QStringLiteral("Faros") } } },
            { QStringLiteral("etiqueta"), book.tagRefs.first().id },
            { QStringLiteral("etiqueta_nombre"), QStringLiteral("Mar") },
            { QStringLiteral("coleccion"), f.store->collections().first().id },
            { QStringLiteral("coleccion_nombre"), f.store->collections().first().name },
        };
        QString missing;
        QCOMPARE(f.store->resolveSearch(saved, missing), saved);
        QVERIFY(missing.isEmpty());
        // Con otro nombre, es el mismo autor; unido a otro, es ese otro.
        QVERIFY(f.store->renameAuthor(book.people.first().id, QStringLiteral("J. Ferrán")));
        QCOMPARE(f.store->resolveSearch(saved, missing), saved);
        qint64 other = 0;
        for (const AuthorInfo &author : f.store->authors()) {
            if (author.name == QLatin1String("Eva Nadal"))
                other = author.id;
        }
        QVERIFY(f.store->mergeAuthors(other, { book.people.first().id }));
        QCOMPARE(f.store->resolveSearch(saved, missing).value(QStringLiteral("autor")).toObject().value(QStringLiteral("id")).toInteger(), other);
        QVERIFY(missing.isEmpty());
        // Los números que no son de lo que dicen: se busca por el nombre.
        QJsonObject moved = saved;
        moved[QStringLiteral("etiqueta")] = 999;
        moved[QStringLiteral("coleccion")] = 999;
        moved[QStringLiteral("serie")] = QJsonObject { { QStringLiteral("id"), 999 }, { QStringLiteral("nombre"), QStringLiteral("FAROS") } };
        const QJsonObject found = f.store->resolveSearch(moved, missing);
        QCOMPARE(found.value(QStringLiteral("etiqueta")), saved.value(QStringLiteral("etiqueta")));
        QCOMPARE(found.value(QStringLiteral("coleccion")), saved.value(QStringLiteral("coleccion")));
        QCOMPARE(found.value(QStringLiteral("serie")).toObject().value(QStringLiteral("id")), QJsonValue(*book.seriesId));
        QVERIFY(missing.isEmpty());
        // Y lo que ya no está, aunque su número lo tenga otro.
        for (const char *field : { "etiqueta", "coleccion" }) {
            QJsonObject gone = saved;
            gone[QLatin1String(field) + QStringLiteral("_nombre")] = QStringLiteral("Inventada");
            missing.clear();
            f.store->resolveSearch(gone, missing);
            QCOMPARE(missing, QStringLiteral("Inventada"));
        }
        for (const char *field : { "autor", "serie" }) {
            QJsonObject gone = saved;
            gone[QLatin1String(field)] = QJsonObject { { QStringLiteral("id"), 1 }, { QStringLiteral("nombre"), QStringLiteral("Nadie Inventado") } };
            missing.clear();
            f.store->resolveSearch(gone, missing);
            QCOMPARE(missing, QStringLiteral("Nadie Inventado"));
        }
        // Las de antes no llevan los nombres: vale el número.
        QJsonObject old = saved;
        old.remove(QStringLiteral("etiqueta_nombre"));
        old.remove(QStringLiteral("coleccion_nombre"));
        missing.clear();
        QCOMPARE(f.store->resolveSearch(old, missing).value(QStringLiteral("coleccion")), saved.value(QStringLiteral("coleccion")));
        QVERIFY(missing.isEmpty());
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
        for (qint64 file = 2; file <= 25; file += 3)
            f.spoil(file, file % 2 ? IssueType::Corrupt : IssueType::Protected, file % 2);

        QList<QStringList> states;
        const auto work = [&] { return qint64(1 + next(25)); };
        for (int step = 0; step < 80; ++step) {
            const QStringList before = f.dump();
            const std::optional<Change> last = f.store->lastChange();
            try {
                switch (next(14)) {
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
                f.store->groupWorks({ { work(), work(), work() }, { work(), work() } }, next(2) == 1);
                break;
            case 5:
                f.store->splitWork(work());
                break;
            case 6: {
                // De vez en cuando, muchos: no se apuntan pareja a pareja.
                QList<qint64> group { work(), work(), work() };
                for (int i = next(3) ? 0 : 12; i > 0; --i)
                    group << work();
                f.store->rejectGroups({ group });
                break;
            }
            case 7: {
                const QList<AuthorInfo> authors = f.store->authors();
                // No siempre, o acabarían siendo todos el mismo.
                if (authors.size() > 3)
                    f.store->mergeAuthors(authors[next(int(authors.size()))].id,
                        { authors[next(int(authors.size()))].id, authors[next(int(authors.size()))].id },
                        next(3) ? QString() : QStringLiteral("Unido Autor %1").arg(step));
                break;
            }
            // Cómo se escribe un nombre, sin que deje de ser el mismo.
            case 9: {
                const BookView b = f.book(work());
                BookEdit e;
                if (!b.people.isEmpty() && !b.authors.first().contains(QLatin1Char('(')))
                    e.authors = QStringList { next(2) ? b.authors.first().toUpper() : b.authors.first().toLower() };
                if (!b.series.isEmpty())
                    e.series = next(2) ? b.series.toUpper() : b.series.toLower();
                if (!b.tags.isEmpty()) {
                    e.tags = b.tags;
                    (*e.tags)[0] = next(2) ? b.tags[0].toUpper() : b.tags[0].toLower();
                }
                if (b.workId && !e.isEmpty())
                    f.store->editBooks({ b.workId }, e);
                break;
            }
            case 10:
                f.store->saveSearch(QStringLiteral("Búsqueda %1").arg(next(3)), QStringLiteral("{\"t\":%1}").arg(next(3)));
                break;
            case 11: {
                const QList<SavedSearch> searches = f.store->savedSearches();
                if (!searches.isEmpty())
                    f.store->deleteSearch(searches[next(int(searches.size()))].id);
                break;
            }
            case 12: {
                // Los ficheros no existen: aquí solo se mira lo que se apunta.
                const qint64 keeper = work();
                QList<Discarded> gone;
                for (int i = 1 + next(3); i > 0; --i) {
                    if (const qint64 file = work(); file != keeper)
                        gone.append({ { file, keeper, DiscardReason::SameFormat, false },
                            QStringLiteral("papelera/%1").arg(file) });
                }
                f.store->discardFiles(gone);
                break;
            }
            case 13: {
                // Los que tienen algún problema, sin que se quede otro en su lugar.
                QList<Discarded> gone;
                const QList<Issue> issues = f.store->issues();
                for (int i = 1 + next(3); i > 0 && !issues.isEmpty(); --i) {
                    const Issue &issue = issues[next(int(issues.size()))];
                    gone.append({ { *issue.fileId, 0, DiscardReason::Faulty, false, issue.type },
                        QStringLiteral("papelera/%1").arg(*issue.fileId) });
                }
                f.store->discardFiles(gone);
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
        QVERIFY(!f.store->lastUndone());
        QList<QStringList> all = states; // todos los estados por los que se ha pasado, el de ahora también
        all.append(f.dump());
        while (!states.isEmpty()) {
            const QStringList expected = states.takeLast();
            std::optional<Change> change;
            try {
                change = f.undo();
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

        // Y rehacerlo: primero todo, y luego yendo y viniendo al azar.
        qsizetype at = 0;
        const auto step = [&](bool forward) {
            try {
                const std::optional<Change> before = forward ? f.store->lastUndone() : f.store->lastChange();
                const std::optional<Change> change = forward ? f.redo(before->id) : f.undo(before->id);
                QVERIFY(change.has_value());
                QCOMPARE(int(change->type), int(before->type));
                QCOMPARE(change->count, before->count);
                QCOMPARE(change->work, before->work);
            } catch (const Error &e) {
                QFAIL(qPrintable(e.message() + e.details()));
            }
            at += forward ? 1 : -1;
            const QStringList now = f.dump();
            for (qsizetype i = 0; i < now.size(); ++i) {
                if (now[i] != all[at][i])
                    qWarning().noquote() << "estado" << at << (forward ? "al rehacer" : "al deshacer") << "\n" << now[i] << "\n" << all[at][i];
            }
            QCOMPARE(now, all[at]);
        };
        while (at + 1 < all.size()) {
            step(true);
            if (QTest::currentTestFailed())
                return;
        }
        QVERIFY(!f.store->lastUndone());
        QVERIFY(!f.store->redo().has_value());
        for (int i = 0; i < 60; ++i) {
            const bool forward = at == 0 || (at + 1 < all.size() && next(2));
            step(forward);
            if (QTest::currentTestFailed())
                return;
        }
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // Hecha otra cosa, lo deshecho ya no se puede rehacer; y lo que se ve es lo que se rehace.
    // Lo corregido en el libro del que se quita el fichero no se pierde: pasa al que se queda.
    void discardingKeepsTheCorrections()
    {
        Fixture f;
        const qint64 mine = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 other = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        BookEdit edit;
        edit.title = QStringLiteral("El faro del norte");
        f.store->editBooks({ mine }, edit);
        const QStringList before = f.dump();
        QCOMPARE(f.store->discardFiles(
                     { { { f.fileOf(mine), f.fileOf(other), DiscardReason::Identical, false }, QStringLiteral("p") } }),
            1);
        QCOMPARE(f.titles({}), QStringList { QStringLiteral("El faro del norte") });
        const std::optional<Change> change = f.store->lastChange();
        QVERIFY(change && change->type == ChangeType::Discard);
        QCOMPARE(change->count, 1);
        QCOMPARE(change->lost, 0);
        QCOMPARE(change->name, QStringLiteral("El faro del norte"));
        QVERIFY(f.undo());
        QCOMPARE(f.dump(), before);
        // Quitar lo que ya no está no es nada.
        QVERIFY(f.redo(f.store->lastUndone()->id));
        QCOMPARE(f.store->discardFiles(
                     { { { f.fileOf(mine), f.fileOf(other), DiscardReason::Identical, false }, QStringLiteral("p") } }),
            0);
    }

    // El de un problema vuelve tal como estaba, con su problema; y el libro, con lo corregido.
    void discardedForAProblemComesBackTheSame()
    {
        Fixture f;
        const qint64 broken = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        f.add(QStringLiteral("La goleta"), QStringLiteral("Eva Nadal"));
        BookEdit edit;
        edit.title = QStringLiteral("El faro del norte");
        f.store->editBooks({ broken }, edit);
        const qint64 file = f.fileOf(broken);
        f.spoil(file, IssueType::Corrupt, true);
        const QStringList before = f.dump();
        const Discard discard { file, 0, DiscardReason::Faulty, false, IssueType::Corrupt };
        QCOMPARE(f.store->discardFiles({ { discard, QStringLiteral("p") } }), 1);
        QCOMPARE(f.titles({}), QStringList { QStringLiteral("La goleta") });
        QVERIFY(f.store->issues().isEmpty());
        QVERIFY(f.store->lastChange()->type == ChangeType::DiscardFaulty);
        QVERIFY(f.undo());
        QCOMPARE(f.dump(), before);
        const QList<Discard> again = f.store->discardsToRedo(f.store->lastUndone()->id);
        QCOMPARE(again.size(), 1);
        QVERIFY(again[0].reason == DiscardReason::Faulty && again[0].issue == IssueType::Corrupt);
        QVERIFY(f.redo(f.store->lastUndone()->id));
        // Si el escaneo ya lo ha encontrado otra vez en su sitio, y bien, deshacerlo no le devuelve el problema.
        f.rescan(broken, Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") }), 9);
        QVERIFY(f.undo());
        QVERIFY(f.store->issues().isEmpty());
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // Solo se ofrece quitar lo que está mal por el libro, y si está a mano.
    void whichProblemsCanBeRemoved()
    {
        Fixture f;
        QList<qint64> files;
        for (int type = 0; type <= int(IssueType::NameClash); ++type) {
            files << f.fileOf(f.add(QStringLiteral("Libro %1").arg(type), QStringLiteral("Eva Nadal")));
            f.spoil(files.last(), static_cast<IssueType>(type), false);
        }
        Issue loose; // el catálogo de Calibre, por ejemplo
        loose.collectionId = f.collection.id;
        loose.path = QStringLiteral("metadata.db");
        f.store->addIssue(loose);
        const auto removable = [&] {
            QSet<IssueType> types;
            const QList<Issue> issues = f.store->issues();
            for (const Issue &issue : issues) {
                if (issue.removable)
                    types << issue.type;
                const qint64 size = issue.type == IssueType::Empty ? 0 : 1000;
                if (issue.removable && (!issue.fileId || issue.size != size || issue.external))
                    types << IssueType::NameClash;
            }
            return types;
        };
        QCOMPARE(f.store->issues().size(), 10);
        QCOMPARE(removable(),
            (QSet<IssueType> { IssueType::Empty, IssueType::Corrupt, IssueType::Protected, IssueType::WrongFormat }));
        f.store->setAccessible(files[int(IssueType::Empty)], false);
        QVERIFY(!removable().contains(IssueType::Empty));
        f.store->setCollectionAvailable(f.collection.id, false);
        QVERIFY(removable().isEmpty());
    }

    // Lo que se borró del todo no vuelve, y deshacerlo no separa los libros ni se puede rehacer; pero no estorba
    // para deshacer lo anterior.
    void discardedForGoodDoesNotComeBack()
    {
        Fixture f;
        const qint64 one = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 two = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        BookEdit edit;
        edit.title = QStringLiteral("Corregido");
        f.store->editBooks({ one }, edit);
        f.store->discardFiles({ { { f.fileOf(one), f.fileOf(two), DiscardReason::SameFormat, true }, QString() } });
        QCOMPARE(f.store->lastChange()->lost, 1);
        QVERIFY(f.store->undo());
        QCOMPARE(f.titles({}), QStringList { QStringLiteral("Corregido") });
        QVERIFY(!f.store->lastUndone());
        QVERIFY(f.store->lastChange()->type == ChangeType::Edit);
        QVERIFY(f.store->undo());
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void onlySoundFilesAreCandidates()
    {
        Fixture f;
        const auto add = [&](const QString &path, quint64 hash = 0) {
            return f.fileOf(
                f.add(Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") }), path, hash));
        };
        const qint64 good = add(QStringLiteral("a.epub"));
        const qint64 other = add(QStringLiteral("b.epub"));
        const qint64 broken = add(QStringLiteral("c.epub"));
        const qint64 hidden = add(QStringLiteral("d.epub"));
        const qint64 gone = add(QStringLiteral("e.epub"));
        const qint64 strange = add(QStringLiteral("f.epub"));
        add(QStringLiteral("g.part1.rar"));
        f.store->markUnreadable(broken, Fixture::file(QStringLiteral("c.epub"), 1));
        f.store->setAccessible(hidden, false);
        f.store->markMissing(gone);
        Issue issue;
        issue.collectionId = f.collection.id;
        issue.fileId = strange;
        issue.path = QStringLiteral("f.epub");
        issue.type = IssueType::Protected;
        f.store->addIssue(issue);
        f.add(QStringLiteral("La goleta"), QStringLiteral("Eva Nadal"));

        const auto ids = [](const RepeatedBook &book) {
            QList<qint64> list;
            for (const RepeatedFile &file : book.files)
                list << file.id;
            return list;
        };
        const QList<RepeatedBook> books = f.store->repeatedBooks();
        QCOMPARE(books.size(), 1);
        QCOMPARE(ids(books[0]), (QList<qint64> { good, other }));
        QCOMPARE(books[0].title, QStringLiteral("El faro"));
        // Con el disco desconectado, ninguno.
        f.store->setCollectionAvailable(f.collection.id, false);
        QVERIFY(f.store->repeatedBooks().isEmpty());
    }

    void groupedBooksAreCandidatesToo()
    {
        Fixture f;
        const qint64 one = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 two = f.add(QStringLiteral("La goleta"), QStringLiteral("Eva Nadal"));
        const qint64 three = f.add(QStringLiteral("Mareas"), QStringLiteral("Ana Gil"));
        QVERIFY(f.store->repeatedBooks().isEmpty());
        f.store->groupWorks({ { one, two } });
        QCOMPARE(f.store->repeatedBooks().size(), 1);
        // Si se dan grupos, solo esos, y los que comparten un libro son todo uno.
        const QList<RepeatedBook> asked = f.store->repeatedBooks({ { one, three } });
        QCOMPARE(asked.size(), 1);
        QCOMPARE(asked[0].files.size(), 3);
        // «No son el mismo» se respeta.
        const qint64 four = f.add(QStringLiteral("Mareas"), QStringLiteral("Ana Gil"));
        QCOMPARE(f.store->repeatedBooks().size(), 2);
        f.store->rejectGroups({ { three, four } });
        QCOMPARE(f.store->repeatedBooks().size(), 1);
    }

    void redoIsForgottenByAnotherChange()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Eva Nadal"));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Dos")));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Tres")));
        f.store->undo();
        const qint64 first = f.store->lastUndone()->id;
        f.store->undo();
        QVERIFY(!f.store->redo(first)); // no es lo último
        QCOMPARE(f.book(a).title, QStringLiteral("Uno"));
        QVERIFY(f.store->redo(f.store->lastUndone()->id));
        QCOMPARE(f.book(a).title, QStringLiteral("Dos"));
        QVERIFY(f.store->lastUndone());
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Otro")));
        QVERIFY(!f.store->lastUndone());
        QVERIFY(!f.store->redo());
        QCOMPARE(f.book(a).title, QStringLiteral("Otro"));
        // Deshacer lo rehecho vuelve donde se estaba, y así las veces que haga falta.
        for (int i = 0; i < 3; ++i) {
            QVERIFY(f.store->undo());
            QCOMPARE(f.book(a).title, QStringLiteral("Dos"));
            QVERIFY(f.store->redo());
            QCOMPARE(f.book(a).title, QStringLiteral("Otro"));
        }
    }

    // Se puede rehacer después de cerrar el programa y volver a abrirlo.
    void redoSurvivesClosing()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("c.sqlite"));
        {
            auto store = Store::open(path);
            store->saveSearch(QStringLiteral("Faros"), QStringLiteral("{}"));
            store->undo();
        }
        auto store = Store::open(path);
        QVERIFY(store->savedSearches().isEmpty());
        QCOMPARE(store->lastUndone()->name, QStringLiteral("Faros"));
        QVERIFY(store->redo());
        QCOMPARE(store->savedSearches().size(), 1);
    }

    // Un cambio se guarda tal como se pidió: lo vacío, lo que no se toca y lo que no es texto.
    void redoKeepsExactlyWhatWasAsked()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("Uno"), { QStringLiteral("Eva Nadal") });
        m.series = QStringLiteral("Faros");
        m.seriesIndex = 2;
        m.tags = { QStringLiteral("Mar"), QStringLiteral("Sal") };
        m.description = QStringLiteral("Texto");
        QList<BookEdit> edits(6);
        edits[0].seriesIndex = std::optional<double>(1234567.5);
        edits[1].seriesIndex = std::optional<double>();
        edits[2].series = QString();
        edits[3].description = QString();
        edits[3].tags = QStringList();
        edits[4].addTags = { QStringLiteral("Uno, \"dos\"; tres"), QStringLiteral("ñ\n") };
        edits[4].removeTags = { QStringLiteral("Mar") };
        edits[5].authors = QStringList { QStringLiteral("Gil, Ana"), QStringLiteral("Julio Ferrán") };
        edits[5].isbn = QStringLiteral("0-306-40615-2");
        edits[5].date = QStringLiteral("1985-04-23");
        edits[5].publisher = QStringLiteral("Ediciones <b>Inventadas</b>");
        edits[5].language = QStringLiteral("en");
        for (const BookEdit &e : std::as_const(edits)) {
            const qint64 id = f.add(m);
            const QStringList before = f.dump();
            QCOMPARE(f.store->editBooks({ id }, e), 1);
            const QStringList after = f.dump();
            QVERIFY(f.store->undo());
            QCOMPARE(f.dump(), before);
            QVERIFY(f.store->redo());
            QCOMPARE(f.dump(), after);
        }
    }

    // Entre deshacer y rehacer se ha vuelto a leer el fichero: lo corregido manda, y lo demás es lo de ahora.
    void redoAfterARescan()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Eva Nadal"));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Corregido")));
        f.store->undo();
        BookMetadata m = Fixture::metadata(QStringLiteral("Del fichero"), { QStringLiteral("Ana Gil") });
        f.rescan(a, m, 77);
        QCOMPARE(f.book(a).title, QStringLiteral("Del fichero"));
        QVERIFY(f.store->redo());
        QCOMPARE(f.book(a).title, QStringLiteral("Corregido"));
        QCOMPARE(f.book(a).authors, QStringList { QStringLiteral("Ana Gil") });
        QVERIFY(f.store->undo());
        QCOMPARE(f.book(a).title, QStringLiteral("Del fichero"));
        // Si ya está como se pedía, no hay nada que rehacer, y no se apunta nada.
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Igual")));
        f.store->undo();
        f.rescan(a, Fixture::metadata(QStringLiteral("Igual"), { QStringLiteral("Ana Gil") }), 78);
        const std::optional<Change> last = f.store->lastChange();
        QVERIFY(!f.store->redo());
        QVERIFY(!f.store->lastUndone());
        QCOMPARE(f.store->lastChange().has_value(), last.has_value());
    }

    // Al separar se crea un libro; si al rehacerlo su número lo tiene otro, no se puede.
    void redoDoesNotTakeTheNumberOfAnother()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Eva Nadal"));
        const qint64 b = f.add(QStringLiteral("Dos"), QStringLiteral("Eva Nadal"));
        f.store->groupWorks({ { a, b } });
        const qint64 group = f.store->lastChange()->work;
        // Que no pueda volver a la obra de la que salió: tendrá que crear una.
        f.store->scalar(QStringLiteral("UPDATE edicion SET obra_previa = NULL"));
        QVERIFY(f.store->splitWork(group) > 0);
        const QStringList split = f.dump();
        qint64 created = 0;
        for (const qint64 id : { a, b, qint64(3), qint64(4) }) {
            if (id != group && f.store->book(id) && !f.store->book(id)->files.isEmpty())
                created = std::max(created, id);
        }
        QVERIFY(created > 0);
        f.store->editBooks({ created }, titleEdit(QStringLiteral("El separado")));
        f.store->undo();
        f.store->undo();
        QVERIFY(f.store->redo());
        QCOMPARE(f.dump(), split);
        QVERIFY(f.store->redo());
        QCOMPARE(f.book(created).title, QStringLiteral("El separado"));
        f.store->undo();
        f.store->undo();
        // Entretanto se cataloga otro, que se queda con el número.
        const qint64 other = f.add(QStringLiteral("Otro libro"), QStringLiteral("Ana Gil"));
        QCOMPARE(other, created);
        const QStringList before = f.dump();
        QString message;
        try {
            f.store->redo();
        } catch (const Error &e) {
            message = e.message();
        }
        QVERIFY2(message.contains(QStringLiteral("ya no se puede rehacer")), qPrintable(message));
        QCOMPARE(f.dump(), before);
        QVERIFY(!f.store->lastUndone()); // tampoco lo que se hizo después
        QCOMPARE(f.book(other).title, QStringLiteral("Otro libro"));
    }

    // Lo que se hizo con una versión anterior se deshace, pero no se puede rehacer.
    void undoneFromAnOldVersion()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Eva Nadal"));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Dos")));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Tres")));
        f.store->scalar(QStringLiteral("UPDATE historial SET datos = json_remove(datos, '$.r') WHERE id = 1"));
        QVERIFY(f.store->undo());
        QVERIFY(f.store->lastUndone());
        QVERIFY(f.store->undo());
        QCOMPARE(f.book(a).title, QStringLiteral("Uno"));
        QVERIFY(!f.store->lastUndone());
    }

    // Quitar una colección olvida lo que se podía deshacer, y lo que se podía rehacer.
    void removingACollectionForgetsTheRedo()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Eva Nadal"));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Dos")));
        f.store->undo();
        QVERIFY(f.store->lastUndone());
        f.store->removeCollection(f.collection.id);
        QVERIFY(!f.store->lastUndone());
    }

    // Una operación que se puede deshacer o rehacer habla de un libro por su número: si el libro se quita por
    // ser solo el hueco de uno movido, el número no pasa a otro.
    void numbersInTheHistoryAreNotReused()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Eva Nadal"));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("Dos")));
        f.store->undo();
        const qint64 file = f.store->scalar(QStringLiteral("SELECT id FROM fichero")).toLongLong();
        QVERIFY(f.store->discardUntouched(file));
        QVERIFY(!f.store->book(a) || f.store->book(a)->files.isEmpty());
        SearchQuery everything;
        QCOMPARE(search(*f.store, everything).total, 0);
        const qint64 other = f.add(QStringLiteral("Otro"), QStringLiteral("Ana Gil"));
        QVERIFY(other != a);
        QVERIFY(!f.store->redo());
        QCOMPARE(f.book(other).title, QStringLiteral("Otro"));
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
        QCOMPARE(store->schemaVersion(), builtInMigrations().last().version);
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
        // Con cuatro veces más libros, cuatro veces más: si fuera cuadrático, serían dieciséis. En segundos no
        // se puede decir, que hay ordenadores veinte veces más lentos que otros.
        const auto run = [](int works) -> qint64 {
            Fixture f;
            {
                Store::Transaction t(*f.store);
                for (int i = 0; i < works; ++i)
                    f.add(QStringLiteral("Libro %1").arg(i / 3), QStringLiteral("Ana Gil"));
                t.commit();
            }
            QElapsedTimer timer;
            timer.start();
            const QList<DuplicateGroup> groups = f.store->duplicateGroups();
            QList<QList<qint64>> ids;
            for (const DuplicateGroup &g : groups)
                ids << g.workIds;
            const bool right = ids.size() == works / 3 && f.store->groupWorks(ids) == works / 3 && f.store->undo()
                && f.store->duplicateGroups().size() == works / 3;
            return right ? timer.elapsed() : -1;
        };
        // El ordenador puede estar ocupado con otra cosa justo entonces: lo que cuenta es lo mejor de varias veces.
        qint64 small = 0;
        qint64 large = 0;
        for (int attempt = 0; attempt < 4; ++attempt) {
            small = run(1500);
            large = run(6000);
            QVERIFY(small >= 0 && large >= 0);
            if (large < 6 * small + 500)
                return;
        }
        QFAIL(qPrintable(QStringLiteral("%1 y %2 ms").arg(small).arg(large)));
    }

    // Lo corregido manda también cuando es de la edición: al agrupar o quitar el otro fichero, no se esconde.
    void correctionsOfTheEditionAreKept_data()
    {
        QTest::addColumn<int>("how");
        QTest::newRow("agrupar") << 0;
        QTest::newRow("agrupar con el otro delante") << 1;
        QTest::newRow("quitar el fichero") << 2;
    }

    void correctionsOfTheEditionAreKept()
    {
        QFETCH(int, how);
        Fixture f;
        const qint64 mine = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        BookMetadata rich = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        rich.description = QStringLiteral("Un faro.");
        rich.date = QStringLiteral("2001");
        rich.isbn = QStringLiteral("9780306406157");
        const qint64 other = f.add(rich);
        BookEdit e;
        e.date = QStringLiteral("1950");
        e.language = QStringLiteral("ca");
        e.publisher = QStringLiteral("Editorial Buena");
        QCOMPARE(f.store->editBooks({ mine }, e), 1);
        const QStringList before = f.dump();
        if (how == 0)
            f.store->groupWorks({ { mine, other } });
        else if (how == 1)
            f.store->groupWorks({ { other, mine } }, true);
        else
            f.store->discardFiles({ { { f.fileOf(mine), f.fileOf(other), DiscardReason::Identical, false }, QStringLiteral("p") } });
        const QList<qint64> all = f.store->searchIds({}, SortOrder::Title);
        QCOMPARE(all.size(), 1);
        const BookView book = f.book(all.first());
        QCOMPARE(book.date, *e.date);
        QCOMPARE(book.language, *e.language);
        QCOMPARE(book.publisher, *e.publisher);
        QCOMPARE(f.titles({}, Maintenance::Corrected), QStringList { QStringLiteral("El faro") });
        if (how < 2) {
            f.store->undo();
            QCOMPARE(f.dump(), before);
        }
    }

    // «Corregidos por mí» enseña lo que se puede volver a dejar como estaba.
    void correctedIsWhatCanBeReset()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        const qint64 a = f.add(m), b = f.add(m);
        BookEdit e;
        e.date = QStringLiteral("1950");
        f.store->editBooks({ a, b }, e);
        f.store->groupWorks({ { a, b } });
        const qint64 group = f.store->lastChange()->work;
        QCOMPARE(f.titles({}, Maintenance::Corrected).size(), 1);
        QCOMPARE(f.store->resetBooks({ group }), 1);
        QCOMPARE(f.titles({}, Maintenance::Corrected), QStringList());
        QCOMPARE(f.store->resetBooks({ group }), 0);
    }

    // Un libro agrupado sale por el año que enseña, y no solo por el de la última edición.
    void aGroupIsFoundByTheYearItShows()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        m.date = QStringLiteral("2005");
        const qint64 a = f.add(m), b = f.add(m);
        f.store->groupWorks({ { a, b } });
        const qint64 group = f.store->lastChange()->work;
        BookEdit e;
        e.date = QStringLiteral("1950");
        f.store->editBooks({ group }, e);
        QCOMPARE(f.book(group).date, *e.date);
        const auto found = [&](int from, int to) {
            SearchFilter filter;
            filter.yearFrom = from;
            filter.yearTo = to;
            return f.store->searchIds({}, SortOrder::Title, filter).size();
        };
        QCOMPARE(found(1950, 1950), 1);
        QCOMPARE(found(2005, 0), 1);
        QCOMPARE(found(0, 1949), 0);
        QCOMPARE(found(1951, 2004), 0);
        QCOMPARE(found(2006, 0), 0);
    }

    // El artículo que se salta al ordenar es el del idioma del libro, se llegue como se llegue. De eso depende también que
    // se proponga como repetido.
    void theTitleSortFollowsTheLanguage()
    {
        Fixture f;
        const auto sort = [&](qint64 id) {
            return f.store->scalar(QStringLiteral("SELECT titulo_orden FROM obra WHERE id = ?"), { id }).toString();
        };
        BookMetadata m = Fixture::metadata(QStringLiteral("The Lighthouse"), { QStringLiteral("Eva Nadal") });
        m.language = QStringLiteral("en");
        m.description = QStringLiteral("d");
        const qint64 a = f.add(m);
        m = Fixture::metadata(QStringLiteral("A Sea"), { QStringLiteral("Eva Nadal") });
        m.language = QStringLiteral("en");
        const qint64 b = f.add(m), c = f.add(m);
        QCOMPARE(sort(b), QStringLiteral("sea"));
        const QStringList before = f.dump();
        f.store->groupWorks({ { a, b } });
        QCOMPARE(f.store->lastChange()->work, a);
        f.store->splitWork(a);
        f.store->undo();
        f.store->undo();
        QCOMPARE(sort(b), QStringLiteral("sea"));
        QCOMPARE(f.dump(), before);
        QCOMPARE(f.book(b).duplicates, QList<qint64> { c });

        // Con el título corregido, al leer el fichero otra vez.
        m = Fixture::metadata(QStringLiteral("x"), { QStringLiteral("Julio Ferrán") });
        const qint64 d = f.add(m);
        f.store->editBooks({ d }, titleEdit(QStringLiteral("The Sea")));
        QCOMPARE(sort(d), QStringLiteral("the sea"));
        m.language = QStringLiteral("en");
        f.rescan(d, m, 99);
        QCOMPARE(sort(d), QStringLiteral("sea"));
    }

    // El de los otros dos vuelve a su título, y no se queda con el que se corrigió en el que ya no está.
    void splittingWhenTheOwnerIsGone()
    {
        Fixture f;
        QVERIFY(QDir(f.dir.path()).mkpath(QStringLiteral("otros")));
        const Collection other = f.store->addCollection(QStringLiteral("Otros"), f.dir.filePath(QStringLiteral("otros")));
        const auto resolved = resolveBook(Fixture::metadata(QStringLiteral("A"), { QStringLiteral("Julio Ferrán") }), std::nullopt, {},
            QStringLiteral("a.epub"), [](const QString &) { return false; });
        f.store->insertBook(other.id, Fixture::file(QStringLiteral("a.epub"), 7), resolved);
        const qint64 a = f.store->searchIds({}, SortOrder::Title).first();
        const qint64 b = f.add(QStringLiteral("B"), QStringLiteral("Julio Ferrán"));
        const qint64 c = f.add(QStringLiteral("C"), QStringLiteral("Julio Ferrán"));
        f.store->editBooks({ a }, titleEdit(QStringLiteral("A corregido")));
        f.store->editBooks({ b }, titleEdit(QStringLiteral("B corregido")));
        f.store->groupWorks({ { a, b, c } });
        const qint64 group = f.store->lastChange()->work;
        QCOMPARE(group, a);
        f.store->removeCollection(other.id);
        const QStringList before = f.dump();
        QCOMPARE(f.store->splitWork(group), 2);
        const QStringList apart = f.dump();
        QCOMPARE(f.titles({}), (QStringList { QStringLiteral("B corregido"), QStringLiteral("C") }));
        QVERIFY(f.store->undo());
        QCOMPARE(f.dump(), before);
        QVERIFY(f.store->redo());
        QCOMPARE(f.dump(), apart);
    }

    // Un nombre mal escrito que se deshizo no impide escribirlo bien.
    void aNameWithoutBooksIsSpelledAgain()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("Uno"), QStringLiteral("Ana Gil"));
        BookEdit e;
        e.authors = QStringList { QStringLiteral("julio ferran") };
        f.store->editBooks({ a }, e);
        f.store->undo();
        const QStringList before = f.dump();
        e.authors = QStringList { QStringLiteral("Julio Ferrán") };
        f.store->editBooks({ a }, e);
        QCOMPARE(f.book(a).authors, *e.authors);
        f.store->undo();
        QCOMPARE(f.dump(), before);
        f.store->redo();
        QCOMPARE(f.book(a).authors, *e.authors);
    }

    // El historial dice el libro del que se acaba de decir algo.
    void rejectingNamesTheRightBook()
    {
        Fixture f;
        const auto add = [&](const char *title) { return f.add(QString::fromLatin1(title), QStringLiteral("Eva Nadal")); };
        const qint64 a = add("Uno"), b = add("Uno"), c = add("Dos"), d = add("Dos");
        QCOMPARE(f.store->rejectGroups({ { a, b } }), 1);
        QCOMPARE(f.store->rejectGroups({ { a, b }, { c, d } }), 1);
        QCOMPARE(f.store->lastChange()->name, QStringLiteral("Dos"));
    }

    void aMissingCoverIsNotACover()
    {
        Fixture f;
        BookMetadata m = Fixture::metadata(QStringLiteral("El faro"), { QStringLiteral("Julio Ferrán") });
        m.coverPath = QStringLiteral("p.jpg");
        const qint64 a = f.add(m);
        const qint64 b = f.add(QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        const qint64 file = f.fileOf(a);
        f.store->groupWorks({ { a, b } });
        QCOMPARE(f.titles({}, Maintenance::NoCover), QStringList());
        f.store->markMissing(file);
        QCOMPARE(f.titles({}, Maintenance::NoCover).size(), 1);
    }

    // En Linux son dos carpetas, y cada una enseña lo suyo.
    void foldersThatDifferInCase()
    {
        Fixture f;
        f.add(Fixture::metadata(QStringLiteral("Uno"), { QStringLiteral("Eva") }), QStringLiteral("Novela/a.epub"));
        f.add(Fixture::metadata(QStringLiteral("Dos"), { QStringLiteral("Eva") }), QStringLiteral("novela/b.epub"));
        f.add(Fixture::metadata(QStringLiteral("Tres"), { QStringLiteral("Eva") }), QStringLiteral("Novela 2/c.epub"));
        const Facets facets = f.store->facets();
        QCOMPARE(facets.collections.first().folders.size(), 3);
        for (const Facet &folder : facets.collections.first().folders) {
            SearchFilter filter;
            filter.collectionId = f.collection.id;
            filter.folder = folder.name;
            QCOMPARE(f.store->searchIds({}, SortOrder::Title, filter).size(), folder.count);
        }
    }
};

QTEST_GUILESS_MAIN(TestEdit)
#include "tst_edit.moc"
