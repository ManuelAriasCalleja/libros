// El servicio en hilos que usa la ventana, y los filtros de la búsqueda.

#include "../../core/tests/TimeLimit.hpp"
#include "EpubBuilder.hpp"
#include "SignalRecorder.hpp"
#include "libros/Library.hpp"
#include "libros/formats/Formats.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <chrono>
#include <cstdlib> // define __GLIBC__
#include <thread>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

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
        const SignalRecorder idle(library.get(), &Library::scanIdle);
        library->addFolder(path(folder));
        QVERIFY(idle.wait());
    }

    QList<qint64> search(const SearchQuery &query)
    {
        const SignalRecorder done(library.get(), &Library::searchDone);
        library->search(query);
        return done.wait() ? std::get<1>(done.first()) : QList<qint64> { -1 };
    }

    Facets facets()
    {
        const SignalRecorder ready(library.get(), &Library::facetsReady);
        library->loadFacets();
        return ready.wait() ? std::get<0>(ready.first()) : Facets();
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

#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
// Lo que ocupa ahora el programa, en KB.
qint64 residentMemory()
{
    QFile status(QStringLiteral("/proc/self/status"));
    if (!status.open(QIODevice::ReadOnly))
        return 0;
    const QList<QByteArray> lines = status.readAll().split('\n');
    for (const QByteArray &line : lines) {
        if (line.startsWith("VmRSS:"))
            return line.mid(6).trimmed().split(' ').first().toLongLong();
    }
    return 0;
}
#endif

} // namespace

// Deja parado el hilo que busca, como si la búsqueda fuera muy lenta, hasta que se destruye o se suelta.
class HeldSearch {
public:
    explicit HeldSearch(Library &library)
        : library_(library)
    {
        // Directa: se ejecuta en el hilo que busca, que se queda esperando dentro de la señal.
        connection_ = QObject::connect(&library, &Library::searchDone, &library, [state = state_] {
            if (state->first.exchange(false)) {
                state->inside.release();
                state->gate.acquire();
            }
        }, Qt::DirectConnection);
    }
    ~HeldSearch() { release(); }
    HeldSearch(const HeldSearch &) = delete;
    HeldSearch &operator=(const HeldSearch &) = delete;

    // Dice si ha quedado parado.
    bool hold()
    {
        library_.search({});
        return state_->inside.tryAcquire(1, 60000);
    }
    void release()
    {
        QObject::disconnect(connection_);
        state_->first = false;
        state_->gate.release();
    }

private:
    struct State {
        std::atomic<bool> first { true };
        QSemaphore inside;
        QSemaphore gate;
    };
    Library &library_;
    std::shared_ptr<State> state_ = std::make_shared<State>();
    QMetaObject::Connection connection_;
};

class TestLibrary : public QObject {
    Q_OBJECT

private slots:
    // NF-6. Lo que un escaneo grande deja libre vuelve al sistema, sin que nadie lo pida.
    void memoryIsGivenBack()
    {
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
        Fixture f;
        // Distintos: los idénticos se comparan entre ellos, y aquí no viene a cuento.
        for (int i = 0; i < 5000; ++i)
            f.write(QStringLiteral("a/%1/Nadal %2, Eva - Un título bastante largo para que ocupe, número %3.txt")
                        .arg(i / 500)
                        .arg(i % 997)
                        .arg(i),
                QByteArray::number(i));
        f.addAndScan(QStringLiteral("a"));
        const SignalRecorder idle(f.library.get(), &Library::scanIdle);
        f.library->scanAll();
        QVERIFY(idle.wait());
        const qint64 after = residentMemory();
        // Sin devolverla se queda donde está, por mucho que se espere. Con ella bajan unos 7 MB.
        QTRY_VERIFY_WITH_TIMEOUT(residentMemory() < after - 3 * 1024, 15000);
#else
        QSKIP("Solo en Linux, y sin los detectores de errores, que cambian cómo se reserva la memoria.");
#endif
    }

    // Lo que el usuario ha corregido se guarda aunque se cierre el programa en ese momento, con el hilo
    // ocupado en otra cosa.
    void whatWasAskedIsSavedWhenClosing()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - El faro.txt"), "uno");
        f.write(QStringLiteral("a/Nadal, Eva - La goleta.txt"), "dos");
        f.addAndScan(QStringLiteral("a"));
        const QList<qint64> ids = f.search({});
        QCOMPARE(ids.size(), 2);
        for (int i = 0; i < 300; ++i)
            f.library->loadDuplicates();
        BookEdit edit;
        edit.title = QStringLiteral("Corregido");
        f.library->edit({ ids[0] }, edit);
        for (int i = 0; i < 300; ++i)
            f.library->loadFacets();
        f.library->group({ ids });
        f.library.reset();
        const auto store = Store::open(f.path(QStringLiteral("datos/c.sqlite")));
        QCOMPARE(store->scalar(QStringLiteral("SELECT count(*) FROM obra WHERE visible = 1")).toInt(), 1);
        QCOMPARE(store->scalar(QStringLiteral("SELECT titulo FROM obra WHERE visible = 1")).toString(), QStringLiteral("Corregido"));
    }

    // Con un escaneo en marcha, quitar la colección y cerrar.
    void removingAndClosing()
    {
        Fixture f;
        for (int i = 0; i < 60; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i) + "x");
        const SignalRecorder started(f.library.get(), &Library::scanStarted);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QVERIFY(started.wait());
        f.library->removeCollection(1);
        f.library.reset();
        QVERIFY(Store::open(f.path(QStringLiteral("datos/c.sqlite")))->collections().isEmpty());
    }

    // Abrir para corregir va detrás de lo que esté pendiente de guardar.
    void booksAreLoadedAfterWhatWasSaved()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - El faro.txt"), "uno");
        f.addAndScan(QStringLiteral("a"));
        const qint64 id = f.search({}).first();
        for (int i = 0; i < 300; ++i)
            f.library->loadDuplicates();
        BookEdit edit;
        edit.tags = QStringList { QStringLiteral("Mar") };
        f.library->edit({ id }, edit);
        const SignalRecorder ready(f.library.get(), &Library::booksReady);
        f.library->loadBooks({ id });
        QVERIFY(ready.wait());
        const QList<BookView> books = std::get<0>(ready.first());
        QCOMPARE(books.size(), 1);
        QCOMPARE(books.first().tags, QStringList { QStringLiteral("Mar") });
        QVERIFY(books.first().corrected.contains(QStringLiteral("etiquetas")));
    }

    // Con otro programa escribiendo más rato de lo normal, la corrección no se pierde.
    void aCorrectionWaitsForItsTurn()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - El faro.txt"), "uno");
        f.addAndScan(QStringLiteral("a"));
        const qint64 id = f.search({}).first();
        std::atomic<bool> held { false };
        std::thread other([&] {
            const auto store = Store::open(f.path(QStringLiteral("datos/c.sqlite")));
            Store::Transaction transaction(*store);
            held = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(11500));
        });
        while (!held)
            QTest::qWait(5);
        const SignalRecorder changed(f.library.get(), &Library::changed);
        const SignalRecorder problem(f.library.get(), &Library::problem);
        BookEdit edit;
        edit.title = QStringLiteral("Corregido");
        f.library->edit({ id }, edit);
        const bool done = changed.wait(30000);
        other.join();
        QVERIFY(done && problem.isEmpty());
    }

    // Con el aviso de un cambio salen «Deshacer» y «Rehacer»: antes tiene que haberse dicho qué. Si no, pulsarlos
    // enseguida no hacía nada.
    void theHistoryGoesBeforeTheNotice()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - El faro.txt"), "uno");
        f.addAndScan(QStringLiteral("a"));
        const qint64 id = f.search({}).first();
        // En el hilo que avisa, y no en este: lo que se mira es el orden.
        std::atomic<bool> canUndo { false }, canRedo { false };
        std::atomic<int> notices { 0 }, right { 0 };
        connect(f.library.get(), &Library::historyReady, this, [&](bool has) { canUndo = has; }, Qt::DirectConnection);
        connect(f.library.get(), &Library::undoneReady, this, [&](bool has) { canRedo = has; }, Qt::DirectConnection);
        connect(
            f.library.get(), &Library::changed, this,
            [&](const Change &, bool undone) {
                right += (undone ? canRedo && !canUndo : canUndo && !canRedo) ? 1 : 0;
                ++notices;
            },
            Qt::DirectConnection);
        BookEdit edit;
        edit.title = QStringLiteral("Corregido");
        f.library->edit({ id }, edit);
        f.library->undo();
        f.library->redo();
        QTRY_COMPARE_WITH_TIMEOUT(notices.load(), 3, 15000);
        QCOMPARE(right.load(), 3);
        f.library.reset(); // antes que las variables
    }

    // Lo que no cambia nada no se anuncia, y menos como si fuera otra cosa.
    void nothingChangedIsNotAnnounced()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - El faro.txt"), "uno");
        f.addAndScan(QStringLiteral("a"));
        const qint64 id = f.search({}).first();
        BookEdit edit;
        edit.title = QStringLiteral("Corregido");
        {
            const SignalRecorder changed(f.library.get(), &Library::changed);
            f.library->edit({ id }, edit);
            QVERIFY(changed.wait());
        }
        const auto store = Store::open(f.path(QStringLiteral("datos/c.sqlite")));
        const qint64 author = store->authors().first().id;
        const SignalRecorder changed(f.library.get(), &Library::changed);
        const SignalRecorder history(f.library.get(), &Library::historyReady);
        f.library->renameAuthor(author, QStringLiteral("Nadal, Eva"));
        QVERIFY(history.wait());
        f.library->edit({ id }, edit);
        QTest::qWait(200);
        QVERIFY(changed.isEmpty());
    }

    // Lo que ya no se puede rehacer se dice, y deja de ofrecerse.
    void redoThatIsNoLongerPossible()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - El faro.txt"), "uno");
        f.addAndScan(QStringLiteral("a"));
        const qint64 id = f.search({}).first();
        const SignalRecorder changed(f.library.get(), &Library::changed);
        const SignalRecorder problem(f.library.get(), &Library::problem);
        const SignalRecorder undone(f.library.get(), &Library::undoneReady);
        BookEdit edit;
        edit.title = QStringLiteral("Uno");
        f.library->edit({ id }, edit);
        f.library->undo();
        QTRY_COMPARE(changed.size(), 2);
        QTRY_VERIFY(!undone.isEmpty() && std::get<0>(undone.last()));
        // Como si al rehacerlo hiciera falta un número que ya tiene otro libro.
        Store::open(f.path(QStringLiteral("datos/c.sqlite")))
            ->scalar(QStringLiteral("UPDATE deshecho SET datos = json_set(datos, '$.n_obras', json_array(%1))").arg(id));
        f.library->redo();
        QVERIFY(problem.wait());
        QTRY_VERIFY(!std::get<0>(undone.last()));
        QCOMPARE(changed.size(), 2);
    }

    // Deshacer lo que se ve: si mientras tanto la última es otra, nada.
    void undoingAnOldChangeDoesNothing()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - El faro.txt"), "uno");
        f.addAndScan(QStringLiteral("a"));
        const qint64 id = f.search({}).first();
        const SignalRecorder changed(f.library.get(), &Library::changed);
        BookEdit edit;
        edit.title = QStringLiteral("Uno");
        f.library->edit({ id }, edit);
        edit.title = QStringLiteral("Dos");
        f.library->edit({ id }, edit);
        QTRY_COMPARE(changed.size(), 2);
        const qint64 first = std::get<0>(changed.first()).id;
        f.library->undo(first);
        f.library->undo(first);
        QTest::qWait(200);
        QCOMPARE(changed.size(), 2);
        const auto store = Store::open(f.path(QStringLiteral("datos/c.sqlite")));
        QCOMPARE(store->book(id)->title, QStringLiteral("Dos"));
    }

    // Pedir muchas veces lo mismo no lo encola muchas veces.
    void repeatedRequestsAreOne()
    {
        Fixture f;
        for (int i = 0; i < 20; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i) + "x");
        f.addAndScan(QStringLiteral("a"));
        const SignalRecorder started(f.library.get(), &Library::scanStarted);
        const SignalRecorder idle(f.library.get(), &Library::scanIdle);
        for (int i = 0; i < 40; ++i)
            f.library->scan(1);
        QVERIFY(idle.wait());
        QVERIFY2(started.size() <= 2, qPrintable(QString::number(started.size())));
        const SignalRecorder ready(f.library.get(), &Library::fileReady);
        for (int i = 0; i < 10; ++i)
            f.library->prepareOpen(1, OpenMode::Read);
        QVERIFY(ready.wait());
        QTest::qWait(200);
        QCOMPARE(ready.size(), 1);
        // Pero otra vez, después, sí.
        f.library->prepareOpen(1, OpenMode::Read);
        QTRY_COMPARE(ready.size(), 2);
    }

    // Cambiar de sitio la carpeta con un escaneo en marcha.
    void movingTheFolderWhileScanning()
    {
        Fixture f;
        for (int i = 0; i < 60; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i) + "x");
        const SignalRecorder started(f.library.get(), &Library::scanStarted);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QVERIFY(started.wait());
        if (!QDir(f.dir.path()).rename(QStringLiteral("a"), QStringLiteral("mudada")))
            QSKIP("Aquí no se puede mover una carpeta que se está leyendo.");
        const SignalRecorder problem(f.library.get(), &Library::problem);
        f.library->moveCollection(1, f.path(QStringLiteral("mudada")));
        QTRY_COMPARE_WITH_TIMEOUT(f.search({}).size(), 60, 20000);
        QVERIFY(problem.isEmpty());
    }

    void opensAndTellsIfThereIsAnything()
    {
        Fixture f;
        const SignalRecorder opened(f.library.get(), &Library::opened);
        f.library->open();
        QVERIFY(opened.wait());
        QCOMPARE(std::get<0>(opened.first()), false);
    }

    void aBrokenCatalogIsReported()
    {
        Fixture f;
        f.write(QStringLiteral("roto.sqlite"), QByteArray(5000, 'x'));
        Library library(f.path(QStringLiteral("roto.sqlite")), f.readers);
        const SignalRecorder failed(&library, &Library::openFailed);
        library.open();
        QVERIFY(failed.wait());
        QVERIFY(!std::get<0>(failed.first()).isEmpty());
        // Y no se estropea más de lo que estaba.
        QFile file(f.path(QStringLiteral("roto.sqlite")));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray(5000, 'x'));
    }

    void addFolderScansIt()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        const SignalRecorder started(f.library.get(), &Library::scanStarted);
        const SignalRecorder done(f.library.get(), &Library::scanDone);
        f.addAndScan(QStringLiteral("a"));
        QCOMPARE(started.size(), 1);
        QCOMPARE(done.size(), 1);
        QCOMPARE(std::get<1>(done.first()).added, 1);
        QVERIFY(!f.library->isScanning());
        const QList<qint64> ids = f.search({ QStringLiteral("uno") });
        QCOMPARE(ids.size(), 1);

        const SignalRecorder rows(f.library.get(), &Library::rowsReady);
        f.library->loadRows(ids + QList<qint64> { 9999 });
        QVERIFY(rows.wait());
        const auto list = std::get<0>(rows.first());
        QCOMPARE(list.size(), 1); // el que no existe no da error
        QCOMPARE(list.first().title, QStringLiteral("Uno"));
        QCOMPARE(QFileInfo(list.first().file.path).canonicalFilePath(),
            QFileInfo(f.path(QStringLiteral("a/uno.epub"))).canonicalFilePath());

        const SignalRecorder book(f.library.get(), &Library::bookReady);
        f.library->loadBook(ids.first());
        QVERIFY(book.wait());
        QCOMPARE(std::get<0>(book.first()).people.first().name, QStringLiteral("Ana"));
    }

    void errorsArriveAsMessages()
    {
        Fixture f;
        f.addAndScan(QStringLiteral("a"));
        const SignalRecorder problem(f.library.get(), &Library::problem);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QVERIFY(problem.wait());
        // I-5: sin rutas ni términos técnicos.
        const QString message = std::get<0>(problem.first());
        QVERIFY2(!message.contains(f.dir.path()) && !message.contains(QLatin1String("SQL")), qPrintable(message));
    }

    void onlyTheLastSearchIsAnswered()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.addAndScan(QStringLiteral("a"));
        // Con el hilo ocupado, para que las cincuenta se acumulen: si no, uno rápido puede ir
        // contestándolas según llegan, y tampoco estaría mal.
        HeldSearch held(*f.library);
        QVERIFY(held.hold());
        QTest::qWait(0); // la respuesta de la que lo ocupa no cuenta
        SignalRecorder done(f.library.get(), &Library::searchDone);
        quint64 last = 0;
        for (int i = 0; i < 50; ++i)
            last = f.library->search({ QStringLiteral("u") });
        held.release();
        QVERIFY(done.wait(60000));
        QTest::qWait(200);
        QCOMPARE(done.size(), 1);
        QCOMPARE(std::get<0>(done.first()), last);
    }

    // Una búsqueda lenta no puede dejar sin ficha ni sin filas lo que ya está en la lista (NF-7).
    void aSlowSearchDoesNotStopTheRest()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.addAndScan(QStringLiteral("a"));
        const QList<qint64> ids = f.search({ QStringLiteral("uno") });
        QCOMPARE(ids.size(), 1);
        HeldSearch held(*f.library);
        QVERIFY(held.hold());
        SignalRecorder rows(f.library.get(), &Library::rowsReady);
        SignalRecorder books(f.library.get(), &Library::bookReady);
        SignalRecorder facets(f.library.get(), &Library::facetsReady);
        f.library->loadRows(ids);
        f.library->loadBook(ids.first());
        f.library->loadFacets();
        QVERIFY(rows.wait());
        QVERIFY(books.wait());
        QVERIFY(facets.wait());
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
        const SignalRecorder ready(f.library.get(), &Library::bookReady);
        f.library->loadBook(f.search(one).first());
        QVERIFY(ready.wait());
        const BookView book = std::get<0>(ready.first());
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
        const SignalRecorder rows(f.library.get(), &Library::rowsReady);
        f.library->loadRows(f.search({ QStringLiteral("uno") }));
        QVERIFY(rows.wait());
        const qint64 file = std::get<0>(rows.first()).first().file.fileId;

        const SignalRecorder ready(f.library.get(), &Library::fileReady);
        f.library->prepareOpen(file, OpenMode::Read);
        QVERIFY(ready.wait());

        SignalRecorder problem(f.library.get(), &Library::problem);
        QVERIFY(QFile::remove(f.path(QStringLiteral("a/uno.epub"))));
        f.library->prepareOpen(file, OpenMode::Read);
        QVERIFY(problem.wait());
        QVERIFY(std::get<0>(problem.first()).contains(QStringLiteral("Actualizar")));

#ifndef Q_OS_WIN
        // No poder mirar no es que no esté.
        if (::geteuid() != 0) {
            f.write(QStringLiteral("a/uno.epub"), "x");
            const QFile::Permissions before = QFile::permissions(f.path(QStringLiteral("a")));
            problem.clear();
            QVERIFY(QFile::setPermissions(f.path(QStringLiteral("a")), QFile::Permissions()));
            f.library->prepareOpen(file, OpenMode::Read);
            const bool said = problem.wait();
            QVERIFY(QFile::setPermissions(f.path(QStringLiteral("a")), before));
            QVERIFY(said);
            QVERIFY2(std::get<0>(problem.first()).contains(QStringLiteral("permiso")), qPrintable(std::get<0>(problem.first())));
        }
#endif

        problem.clear();
        QVERIFY(QDir().rename(f.path(QStringLiteral("a")), f.path(QStringLiteral("desconectado"))));
        f.library->prepareOpen(file, OpenMode::ShowInFolder);
        QVERIFY(problem.wait());
        QVERIFY(std::get<0>(problem.first()).contains(QStringLiteral("no está disponible")));
        QCOMPARE(ready.size(), 1);
    }

    // Si una vez no se ha podido abrir el catálogo, a la siguiente se vuelve a intentar.
    void openingAfterAFailure()
    {
#ifdef Q_OS_WIN
        QSKIP("En Windows no se puede apartar un catálogo que está abierto.");
#endif
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(QStringLiteral("Uno"), QStringLiteral("Ana")));
        f.addAndScan(QStringLiteral("a"));
        const SignalRecorder rows(f.library.get(), &Library::rowsReady);
        f.library->loadRows(f.search({ QStringLiteral("uno") }));
        QVERIFY(rows.wait());
        const qint64 file = std::get<0>(rows.first()).first().file.fileId;
        const QString catalog = f.library->catalogPath();
        QVERIFY(QFile::rename(catalog, catalog + QStringLiteral(".aparte")));
        QVERIFY(QDir().mkpath(catalog));
        const SignalRecorder problem(f.library.get(), &Library::problem);
        f.library->prepareOpen(file, OpenMode::Read);
        QVERIFY(problem.wait());
        QVERIFY(QDir().rmdir(catalog));
        QVERIFY(QFile::rename(catalog + QStringLiteral(".aparte"), catalog));
        const SignalRecorder ready(f.library.get(), &Library::fileReady);
        QTRY_VERIFY_WITH_TIMEOUT((f.library->prepareOpen(file, OpenMode::Read), !ready.isEmpty()), 15000);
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
        const SignalRecorder progress(f.library.get(), &Library::scanProgress);
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 10000);
        const SignalRecorder problem(f.library.get(), &Library::problem);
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
        const SignalRecorder progress(f.library.get(), &Library::scanProgress);
        SignalRecorder idle(f.library.get(), &Library::scanIdle);
        const SignalRecorder done(f.library.get(), &Library::scanDone);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 10000);
        f.library->cancelScan();
        QVERIFY(idle.wait());
        QVERIFY(std::get<1>(done.first()).cancelled);
        QVERIFY(f.facets().books < 400);
        // Lo que se pide después de cancelar sí se hace.
        idle.clear();
        f.library->scanAll();
        QVERIFY(idle.wait());
        QCOMPARE(f.facets().books, 400);
    }

    // Cerrar el programa a mitad del escaneo no se queda colgado ni estropea nada.
    void closingWhileScanning()
    {
        Fixture f;
        for (int i = 0; i < 400; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i));
        const SignalRecorder progress(f.library.get(), &Library::scanProgress);
        f.library->addFolder(f.path(QStringLiteral("a")));
        QTRY_VERIFY_WITH_TIMEOUT(!progress.isEmpty(), 10000);
        QElapsedTimer timer;
        timer.start();
        f.library.reset();
        QVERIFY2(timer.elapsed() < allowed(3000), qPrintable(QString::number(timer.elapsed())));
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
        QVERIFY2(timer.elapsed() < allowed(50), qPrintable(QString::number(timer.elapsed())));
    }
};

QTEST_GUILESS_MAIN(TestLibrary)
#include "tst_library.moc"
