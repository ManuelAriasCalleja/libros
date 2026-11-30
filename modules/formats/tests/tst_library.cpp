// El servicio en hilos que usa la ventana, y los filtros de la búsqueda.

#include "EpubBuilder.hpp"
#include "libros/Library.hpp"
#include "libros/formats/Formats.hpp"

#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <chrono>
#include <thread>

using namespace libros;
using namespace libros::test;

namespace {

// Un lector que tarda: para que haya tiempo de hacer cosas mientras se escanea.
class SlowReader : public FormatReader {
public:
    QString format() const override { return QStringLiteral("lento"); }
    QStringList extensions() const override { return { QStringLiteral("lento") }; }
    int version() const override { return 1; }
    bool extractsMetadata() const override { return true; }
    bool matchesSignature(const QByteArray &) const override { return true; }
    ReadResult read(QIODevice &) const override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return {};
    }
};

struct Fixture {
    QTemporaryDir dir;
    std::shared_ptr<ReaderRegistry> readers = std::make_shared<ReaderRegistry>();
    std::unique_ptr<Library> library;

    Fixture()
    {
        formats::registerAllFormats(*readers);
        readers->add(std::make_unique<SlowReader>());
        QDir(dir.path()).mkpath(QStringLiteral("a"));
        QDir(dir.path()).mkpath(QStringLiteral("b"));
        library = std::make_unique<Library>(dir.filePath(QStringLiteral("datos/c.sqlite")), readers);
    }

    QString path(const QString &relative) const { return dir.filePath(relative); }

    void write(const QString &relative, const QByteArray &data) const
    {
        QDir().mkpath(QFileInfo(path(relative)).absolutePath());
        QFile f(path(relative));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }

    // Añade una carpeta y espera a que se haya escaneado.
    void addAndScan(const QString &folder)
    {
        QSignalSpy idle(library.get(), &Library::scanIdle);
        library->addFolder(path(folder));
        QVERIFY(idle.wait(10000));
    }

    QList<qint64> search(const SearchQuery &query)
    {
        QSignalSpy done(library.get(), &Library::searchDone);
        library->search(query);
        return done.wait(5000) ? done.first().at(1).value<QList<qint64>>() : QList<qint64> { -1 };
    }

    Facets facets()
    {
        QSignalSpy ready(library.get(), &Library::facetsReady);
        library->loadFacets();
        return ready.wait(5000) ? ready.first().first().value<Facets>() : Facets();
    }
};

QByteArray richEpub(const QString &title, const QString &author, const QString &language, const QString &year,
    const QString &tag, const QString &series)
{
    EpubOptions o;
    o.metadata = QStringLiteral("<dc:title>%1</dc:title><dc:creator>%2</dc:creator><dc:language>%3</dc:language>"
                                "<dc:date>%4</dc:date><dc:subject>%5</dc:subject>"
                                "<meta name=\"calibre:series\" content=\"%6\"/>")
                     .arg(title, author, language, year, tag, series)
                     .toUtf8();
    return makeEpub(o);
}

} // namespace

class TestLibrary : public QObject {
    Q_OBJECT

private slots:
    void opensAndTellsIfThereIsAnything()
    {
        Fixture f;
        QSignalSpy opened(f.library.get(), &Library::opened);
        f.library->open();
        QVERIFY(opened.wait(5000));
        QCOMPARE(opened.first().first().toBool(), false);
    }

    void aBrokenCatalogIsReported()
    {
        Fixture f;
        f.write(QStringLiteral("roto.sqlite"), QByteArray(5000, 'x'));
        Library library(f.path(QStringLiteral("roto.sqlite")), f.readers);
        QSignalSpy failed(&library, &Library::openFailed);
        library.open();
        QVERIFY(failed.wait(5000));
        QVERIFY(!failed.first().first().toString().isEmpty());
        // Y no se estropea más de lo que estaba.
        QFile file(f.path(QStringLiteral("roto.sqlite")));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray(5000, 'x'));
    }

    void addFolderScansIt()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        QSignalSpy started(f.library.get(), &Library::scanStarted);
        QSignalSpy done(f.library.get(), &Library::scanDone);
        f.addAndScan(QStringLiteral("a"));
        QCOMPARE(started.size(), 1);
        QCOMPARE(done.size(), 1);
        QCOMPARE(done.first().at(1).value<ScanSummary>().added, 1);
        QVERIFY(!f.library->isScanning());
        const QList<qint64> ids = f.search({ QStringLiteral("uno") });
        QCOMPARE(ids.size(), 1);

        QSignalSpy rows(f.library.get(), &Library::rowsReady);
        f.library->loadRows(ids + QList<qint64> { 9999 });
        QVERIFY(rows.wait(5000));
        const auto list = rows.first().first().value<QList<SearchRow>>();
        QCOMPARE(list.size(), 1); // el que no existe no da error
        QCOMPARE(list.first().title, QStringLiteral("Uno"));
        QCOMPARE(QFileInfo(list.first().file.path).canonicalFilePath(),
            QFileInfo(f.path(QStringLiteral("a/uno.epub"))).canonicalFilePath());

        QSignalSpy book(f.library.get(), &Library::bookReady);
        f.library->loadBook(ids.first());
        QVERIFY(book.wait(5000));
        QCOMPARE(book.first().first().value<BookView>().people.first().name, QStringLiteral("Ana"));
    }

    void errorsArriveAsMessages()
    {
        Fixture f;
        f.addAndScan(QStringLiteral("a"));
        QSignalSpy problem(f.library.get(), &Library::problem);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QVERIFY(problem.wait(5000));
        // I-5: sin rutas ni términos técnicos.
        const QString message = problem.first().first().toString();
        QVERIFY2(!message.contains(f.dir.path()) && !message.contains(QLatin1String("SQL")), qPrintable(message));
    }

    void onlyTheLastSearchIsAnswered()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.addAndScan(QStringLiteral("a"));
        QSignalSpy done(f.library.get(), &Library::searchDone);
        quint64 last = 0;
        for (int i = 0; i < 50; ++i)
            last = f.library->search({ QStringLiteral("u") });
        QTRY_VERIFY(!done.isEmpty() && done.last().first().toULongLong() == last);
        QVERIFY(done.size() < 50);
    }

    void filters()
    {
        Fixture f;
        f.write(QStringLiteral("a/Norte/1.epub"),
            richEpub(QStringLiteral("Faro uno"), QStringLiteral("Julio Ferrán"), QStringLiteral("es"),
                QStringLiteral("1990"), QStringLiteral("Mar"), QStringLiteral("Faros")));
        f.write(QStringLiteral("a/Sur/2.epub"),
            richEpub(QStringLiteral("Faro dos"), QStringLiteral("Eva Nadal"), QStringLiteral("en"),
                QStringLiteral("2005"), QStringLiteral("Tierra"), QStringLiteral("Puertos")));
        f.write(QStringLiteral("a/Sur2/3.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("b/4.epub"), simpleEpub(QStringLiteral("Faro tres"), QStringLiteral("Eva Nadal")));
        f.addAndScan(QStringLiteral("a"));
        f.addAndScan(QStringLiteral("b"));
        const Facets facets = f.facets();
        QCOMPARE(facets.books, 4);
        QCOMPARE(facets.collections.size(), 2);
        QCOMPARE(facets.collections[0].count, 3);
        QCOMPARE(facets.collections[0].folders.size(), 3);
        QCOMPARE(facets.collections[1].folders.size(), 0);
        QCOMPARE(facets.formats.first().name, QStringLiteral("epub"));
        QCOMPARE(facets.formats.first().count, 3);
        QCOMPARE(facets.languages.size(), 2);

        const auto count = [&](const std::function<void(SearchFilter &)> &set, const QString &text = {}) {
            SearchQuery q;
            q.text = text;
            set(q.filter);
            return f.search(q).size();
        };
        const qint64 a = facets.collections[0].collection.id;
        QCOMPARE(count([&](SearchFilter &s) { s.collectionId = a; }), 3);
        QCOMPARE(count([&](SearchFilter &s) { s.collectionId = a; }, QStringLiteral("faro")), 2);
        QCOMPARE(count([&](SearchFilter &s) { s.collectionId = a; s.folder = QStringLiteral("Norte"); }), 1);
        // «Sur» no incluye «Sur2».
        QCOMPARE(count([&](SearchFilter &s) { s.collectionId = a; s.folder = QStringLiteral("Sur"); }), 1);
        QCOMPARE(count([&](SearchFilter &s) { s.format = QStringLiteral("pdf"); }), 1);
        QCOMPARE(count([&](SearchFilter &s) { s.language = QStringLiteral("en"); }), 1);
        QCOMPARE(count([&](SearchFilter &s) { s.yearFrom = 2000; }), 1);
        QCOMPARE(count([&](SearchFilter &s) { s.yearTo = 1990; }), 1);
        QCOMPARE(count([&](SearchFilter &s) { s.yearFrom = 1990; s.yearTo = 2005; }), 2);
        QCOMPARE(count([&](SearchFilter &s) { s.format = QStringLiteral("epub"); s.language = QStringLiteral("es"); }), 2);

        SearchQuery one;
        one.text = QStringLiteral("faro dos");
        QSignalSpy ready(f.library.get(), &Library::bookReady);
        f.library->loadBook(f.search(one).first());
        QVERIFY(ready.wait(5000));
        const BookView book = ready.first().first().value<BookView>();
        QCOMPARE(count([&](SearchFilter &s) { s.authorId = book.people.first().id; }), 2);
        QCOMPARE(count([&](SearchFilter &s) { s.seriesId = book.seriesId; }), 1);
        QCOMPARE(count([&](SearchFilter &s) { s.tagId = book.tagRefs.first().id; }), 1);
    }

    void openingChecksThatTheFileIsThere()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.write(QStringLiteral("a/dos.epub"), simpleEpub(QStringLiteral("Dos"), QStringLiteral("Ana")));
        f.addAndScan(QStringLiteral("a"));
        QSignalSpy rows(f.library.get(), &Library::rowsReady);
        f.library->loadRows(f.search({ QStringLiteral("uno") }));
        QVERIFY(rows.wait(5000));
        const qint64 file = rows.first().first().value<QList<SearchRow>>().first().file.fileId;

        QSignalSpy ready(f.library.get(), &Library::fileReady);
        f.library->prepareOpen(file, OpenMode::Read);
        QVERIFY(ready.wait(5000));

        QSignalSpy problem(f.library.get(), &Library::problem);
        QVERIFY(QFile::remove(f.path(QStringLiteral("a/uno.epub"))));
        f.library->prepareOpen(file, OpenMode::Read);
        QVERIFY(problem.wait(5000));
        QVERIFY(problem.first().first().toString().contains(QStringLiteral("Actualizar")));

        problem.clear();
        QVERIFY(QDir().rename(f.path(QStringLiteral("a")), f.path(QStringLiteral("desconectado"))));
        f.library->prepareOpen(file, OpenMode::ShowInFolder);
        QVERIFY(problem.wait(5000));
        QVERIFY(problem.first().first().toString().contains(QStringLiteral("no está disponible")));
        QCOMPARE(ready.size(), 1);
    }

    // Quitar una colección mientras se escanea: se para, se quita y lo demás sigue.
    void removeWhileScanning()
    {
        Fixture f;
        for (int i = 0; i < 400; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i));
        f.write(QStringLiteral("b/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.library->addFolder(f.path(QStringLiteral("a")));
        f.library->addFolder(f.path(QStringLiteral("b")));
        QSignalSpy progress(f.library.get(), &Library::scanProgress);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 10000);
        QSignalSpy problem(f.library.get(), &Library::problem);
        const Facets facets = f.facets();
        QCOMPARE(facets.collections.size(), 2);
        f.library->removeCollection(facets.collections[0].collection.id);
        QTRY_VERIFY_WITH_TIMEOUT(
            !f.library->isScanning() && f.facets().collections.size() == 1 && f.facets().books == 1, 20000);
        QCOMPARE(problem.size(), 0);
    }

    void cancelStopsWhatIsPending()
    {
        Fixture f;
        for (int i = 0; i < 400; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i));
        QSignalSpy progress(f.library.get(), &Library::scanProgress);
        QSignalSpy idle(f.library.get(), &Library::scanIdle);
        QSignalSpy done(f.library.get(), &Library::scanDone);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 10000);
        f.library->cancelScan();
        QVERIFY(idle.wait(10000));
        QVERIFY(done.first().at(1).value<ScanSummary>().cancelled);
        QVERIFY(f.facets().books < 400);
        // Lo que se pide después de cancelar sí se hace.
        idle.clear();
        f.library->scanAll();
        QVERIFY(idle.wait(30000));
        QCOMPARE(f.facets().books, 400);
    }

    // Cerrar el programa a mitad del escaneo no se queda colgado ni estropea nada.
    void closingWhileScanning()
    {
        Fixture f;
        for (int i = 0; i < 400; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i));
        QSignalSpy progress(f.library.get(), &Library::scanProgress);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 10000);
        QElapsedTimer timer;
        timer.start();
        f.library.reset();
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));
        auto store = Store::open(f.path(QStringLiteral("datos/c.sqlite")));
        QVERIFY(store->integrityProblems().isEmpty());
    }

    // NF-7: ninguna petición hace esperar a quien llama.
    void nothingBlocksTheCaller()
    {
        Fixture f;
        for (int i = 0; i < 200; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i));
        f.library->addFolder(f.path(QStringLiteral("a")));
        QElapsedTimer timer;
        timer.start();
        f.library->search({ QStringLiteral("algo") });
        f.library->loadFacets();
        f.library->loadIssues();
        f.library->scanAll();
        f.library->loadBook(1);
        f.library->prepareOpen(1, OpenMode::Read);
        QVERIFY2(timer.elapsed() < 50, qPrintable(QString::number(timer.elapsed())));
    }
};

QTEST_GUILESS_MAIN(TestLibrary)
#include "tst_library.moc"
