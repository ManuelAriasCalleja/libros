// Copiar libros a un eReader, que aquí es una carpeta con las de su marca.

#include "EpubBuilder.hpp"
#include "SignalRecorder.hpp"
#include "libros/DeviceCopy.hpp"
#include "libros/Library.hpp"
#include "libros/Scanner.hpp"
#include "libros/formats/Formats.hpp"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>

using namespace libros;
using namespace libros::test;

using Stop = CopySummary::Stop;
using Reason = SkippedBook::Reason;

namespace {

struct Fixture {
    QTemporaryDir dir;
    ReaderRegistry readers;
    std::unique_ptr<Store> store;
    Collection collection;
    QList<Volume> volumes;

    Fixture()
    {
        formats::registerAllFormats(readers);
        QDir(dir.path()).mkpath(QStringLiteral("a"));
        store = Store::open(dir.filePath(QStringLiteral("datos/c.sqlite")));
        collection = store->addCollection(QStringLiteral("Mis libros"), path(QStringLiteral("a")));
    }

    QString path(const QString &relative) const { return dir.filePath(relative); }

    void write(const QString &relative, const QByteArray &data) const
    {
        QDir().mkpath(QFileInfo(path(relative)).absolutePath());
        QFile f(path(relative));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }

    QByteArray read(const QString &relative) const
    {
        QFile f(path(relative));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

    void scan() { Scanner(*store, readers).scan(collection.id); }

    qint64 work(const QString &title)
    {
        return store->scalar(QStringLiteral("SELECT id FROM obra WHERE titulo = ?"), { title }).toLongLong();
    }

    Device connect(const QStringList &folders, const QString &label, qint64 freeBytes = 100'000'000)
    {
        for (const QString &folder : folders)
            QDir(dir.path()).mkpath(QStringLiteral("ereader/") + folder);
        volumes = { { path(QStringLiteral("ereader")), label, true, false, freeBytes } };
        return *identifyDevice(volumes.first());
    }
    Device kobo(qint64 freeBytes = 100'000'000) { return connect({ ".kobo" }, "KOBOeReader", freeBytes); }
    Device kindle() { return connect({ "documents", "system/thumbnails" }, "Kindle"); }

    CopySummary copy(const Device &device, const QList<qint64> &ids, const std::atomic<bool> *cancel = nullptr,
        const std::function<void(const CopyProgress &)> &progress = {})
    {
        return copyToDevice(*store, readers, device, ids, [this] { return volumes; }, cancel, progress);
    }

    // Los ficheros que hay en una carpeta, también los ocultos y los que se quedaran a medias.
    QStringList files(const QString &folder) const
    {
        QStringList out;
        QDirIterator it(path(folder), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            out << QDir(path(folder)).relativeFilePath(it.filePath());
        }
        out.sort();
        return out;
    }

    // El contenido y la fecha de todo lo que hay en la colección, carpetas incluidas.
    QMap<QString, QPair<qint64, QByteArray>> snapshot() const
    {
        QMap<QString, QPair<qint64, QByteArray>> out;
        QDirIterator it(path(QStringLiteral("a")), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
            QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            QFile f(it.filePath());
            const QByteArray data = it.fileInfo().isFile() && f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
            out.insert(it.filePath(), { it.fileInfo().lastModified().toMSecsSinceEpoch(), data });
        }
        return out;
    }
};

const QString faro = QStringLiteral("El faro");
const QString goleta = QStringLiteral("La goleta");
const QString ferran = QStringLiteral("Julio Ferrán");
const QString nadal = QStringLiteral("Eva Nadal");

// Que no se pueda comprimir: dentro del epub ocupa lo mismo.
QByteArray noise(int size)
{
    QByteArray data(size, Qt::Uninitialized);
    QRandomGenerator random(1);
    for (char &c : data)
        c = char(random.bounded(256));
    return data;
}

QByteArray mobi(const QByteArray &padding) { return QByteArray(60, '\0') + "BOOKMOBI" + padding; }

} // namespace

class TestCopy : public QObject {
    Q_OBJECT

private slots:
    void copiesWithoutTouchingTheCollection()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.write(QStringLiteral("a/Sur/dos.epub"), simpleEpub(goleta, nadal, noise(3'000'000)));
        f.scan();
        const auto before = f.snapshot();
        const Device kobo = f.kobo();
        QList<CopyProgress> steps;
        const CopySummary summary = f.copy(kobo, { f.work(faro), f.work(goleta) }, nullptr,
            [&](const CopyProgress &p) { steps << p; });
        QCOMPARE(summary.stop, Stop::None);
        QCOMPARE(summary.copied, 2);
        QCOMPARE(summary.skipped.size(), 0);
        QCOMPARE(f.files(QStringLiteral("ereader")),
            (QStringList { "Libros/El faro - Julio Ferrán.epub", "Libros/La goleta - Eva Nadal.epub" }));
        QCOMPARE(f.read(QStringLiteral("ereader/Libros/La goleta - Eva Nadal.epub")), f.read(QStringLiteral("a/Sur/dos.epub")));
        QCOMPARE(f.snapshot(), before); // I-6, E-11
        QCOMPARE(steps.first().done, 0);
        QCOMPARE(steps.last().done, 2);
        QCOMPARE(steps.last().bytes, steps.last().totalBytes);
    }

    void copyingAgainCopiesNothing()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const Device kobo = f.kobo();
        QCOMPARE(f.copy(kobo, { f.work(faro) }).copied, 1);
        const CopySummary again = f.copy(kobo, { f.work(faro) });
        QCOMPARE(again.copied, 0);
        QCOMPARE(again.already, 1);
        QCOMPARE(f.files(QStringLiteral("ereader")).size(), 1);
    }

    void neverReplacesWhatIsThere()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        // Otro libro con el mismo título y el mismo autor: tampoco se pisan entre ellos.
        f.write(QStringLiteral("a/otro.epub"), simpleEpub(faro, ferran, "otra edición"));
        f.scan();
        const Device kobo = f.kobo();
        f.write(QStringLiteral("ereader/Libros/El faro - Julio Ferrán.epub"), "de antes");
        QList<qint64> ids;
        for (int i = 0; i < 2; ++i)
            ids << f.store->scalar(QStringLiteral("SELECT id FROM obra ORDER BY id LIMIT 1 OFFSET ?"), { i }).toLongLong();
        QCOMPARE(f.copy(kobo, ids).copied, 2);
        QCOMPARE(f.files(QStringLiteral("ereader")),
            (QStringList { "Libros/El faro - Julio Ferrán (2).epub", "Libros/El faro - Julio Ferrán (3).epub",
                "Libros/El faro - Julio Ferrán.epub" }));
        QCOMPARE(f.read(QStringLiteral("ereader/Libros/El faro - Julio Ferrán.epub")), QByteArray("de antes"));
        QCOMPARE(f.copy(kobo, ids).already, 2);
    }

    void correctedDataNamesTheCopy()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const qint64 id = f.work(faro);
        BookEdit edit;
        edit.title = QStringLiteral("El faro: 1/2");
        f.store->editBooks({ id }, edit);
        QCOMPARE(f.copy(f.kobo(), { id }).copied, 1);
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList { "Libros/El faro 1 2 - Julio Ferrán.epub" });
    }

    void choosesTheFormatForEachReader()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.write(QStringLiteral("a/El faro viejo.mobi"), mobi("uno"));
        f.write(QStringLiteral("a/dos.epub"), simpleEpub(goleta, nadal));
        f.scan();
        const qint64 both = f.work(faro);
        QCOMPARE(f.store->groupWorks({ { both, f.work(QStringLiteral("El faro viejo")) } }), 1);

        const CopySummary summary = f.copy(f.kindle(), { both, f.work(goleta) });
        QCOMPARE(summary.copied, 1);
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList { "documents/El faro - Julio Ferrán.mobi" });
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().title, goleta);
        QCOMPARE(summary.skipped.first().reason, Reason::Format);
        QCOMPARE(summary.skipped.first().formats, QStringList { "epub" });

        QVERIFY(QDir(f.path(QStringLiteral("ereader"))).removeRecursively());
        QCOMPARE(f.copy(f.kobo(), { both }).copied, 1);
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList { "Libros/El faro - Julio Ferrán.epub" });
    }

    void theExtensionIsTheRightOne()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.kepub.epub"), simpleEpub(faro, ferran));
        f.write(QStringLiteral("a/dos.mobi"), simpleEpub(goleta, nadal)); // es un epub
        f.scan();
        QCOMPARE(f.copy(f.kobo(), { f.work(faro), f.work(goleta) }).copied, 2);
        QCOMPARE(f.files(QStringLiteral("ereader")),
            (QStringList { "Libros/El faro - Julio Ferrán.kepub.epub", "Libros/La goleta - Eva Nadal.epub" }));
    }

    void ifTheyDoNotFitNothingIsCopied()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.write(QStringLiteral("a/dos.epub"), simpleEpub(goleta, nadal, noise(400'000)));
        f.scan();
        const CopySummary summary = f.copy(f.kobo(300'000), { f.work(faro), f.work(goleta) });
        QCOMPARE(summary.stop, Stop::NoSpace);
        QCOMPARE(summary.copied, 0);
        QVERIFY(summary.neededBytes > 400'000);
        QCOMPARE(summary.freeBytes, qint64(300'000));
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList());
        QVERIFY(!QFileInfo::exists(f.path(QStringLiteral("ereader/Libros"))));
    }

    // Desconectado después de elegirlo: en su ruta no se crea nada, que sería en el ordenador.
    void disconnectedBeforeCopying()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const Device kobo = f.kobo();
        f.volumes.clear();
        QCOMPARE(f.copy(kobo, { f.work(faro) }).stop, Stop::Disconnected);
        QVERIFY(!QFileInfo::exists(f.path(QStringLiteral("ereader/Libros"))));
        // Ni si en la misma ruta hay ahora otro.
        QVERIFY(QDir(f.path(QStringLiteral("ereader"))).removeRecursively());
        (void)f.kindle();
        QCOMPARE(f.copy(kobo, { f.work(faro) }).stop, Stop::Disconnected);
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList());
    }

    void aReaderThatIsACollectionIsNotTouched()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const Device kindle = f.kindle();
        f.store->addCollection(QStringLiteral("Mi Kindle"), f.path(QStringLiteral("ereader")));
        const CopySummary summary = f.copy(kindle, { f.work(faro) });
        QCOMPARE(summary.stop, Stop::InsideCollection);
        QCOMPARE(summary.collection, QStringLiteral("Mi Kindle"));
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList());
    }

    // La carpeta del eReader puede ser un enlace a una colección, o la colección un enlace a ella.
    void linksIntoACollection()
    {
#ifdef Q_OS_WIN
        QSKIP("Solo en Linux.");
#else
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const auto before = f.snapshot();
        const Device kobo = f.kobo();
        QVERIFY(QFile::link(f.path(QStringLiteral("a")), f.path(QStringLiteral("ereader/Libros"))));
        const CopySummary summary = f.copy(kobo, { f.work(faro) });
        QCOMPARE(summary.stop, Stop::InsideCollection);
        QCOMPARE(summary.collection, QStringLiteral("Mis libros"));
        QCOMPARE(f.snapshot(), before);

        QVERIFY(QFile::remove(f.path(QStringLiteral("ereader/Libros"))));
        QVERIFY(QDir(f.path(QStringLiteral("ereader"))).mkdir(QStringLiteral("Libros")));
        QVERIFY(QFile::link(f.path(QStringLiteral("ereader/Libros")), f.path(QStringLiteral("b"))));
        f.store->addCollection(QStringLiteral("La otra"), f.path(QStringLiteral("b")));
        QCOMPARE(f.copy(kobo, { f.work(faro) }).stop, Stop::InsideCollection);
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList());
#endif
    }

    // Un enlace que no lleva a nada también ocupa el nombre: no se escribe donde él dice.
    void aDanglingLinkIsNotFollowed()
    {
#ifdef Q_OS_WIN
        QSKIP("Solo en Linux.");
#else
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const Device kobo = f.kobo();
        QVERIFY(QDir(f.path(QStringLiteral("ereader"))).mkdir(QStringLiteral("Libros")));
        const QString link = f.path(QStringLiteral("ereader/Libros/El faro - Julio Ferrán.epub"));
        QVERIFY(QFile::link(f.path(QStringLiteral("a/nuevo.epub")), link));
        QCOMPARE(f.copy(kobo, { f.work(faro) }).copied, 1);
        QVERIFY(QFileInfo(link).isSymLink());
        QCOMPARE(f.files(QStringLiteral("a")), QStringList { QStringLiteral("uno.epub") });
        QVERIFY(QFile::exists(f.path(QStringLiteral("ereader/Libros/El faro - Julio Ferrán (2).epub"))));
#endif
    }

    // Estropeada por el medio, empieza, acaba y mide lo mismo que la buena.
    void aDamagedCopyIsNotTheBook()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran, noise(3'000'000)));
        f.scan();
        const Device kobo = f.kobo();
        QCOMPARE(f.copy(kobo, { f.work(faro) }).copied, 1);
        const QString copy = QStringLiteral("ereader/Libros/El faro - Julio Ferrán.epub");
        QByteArray data = f.read(copy);
        QCOMPARE(data, f.read(QStringLiteral("a/uno.epub")));
        data.replace(data.size() / 2, 4096, QByteArray(4096, '\0'));
        f.write(copy, data);
        const CopySummary summary = f.copy(kobo, { f.work(faro) });
        QCOMPARE(summary.already, 0);
        QCOMPARE(summary.copied, 1);
        QCOMPARE(f.read(QStringLiteral("ereader/Libros/El faro - Julio Ferrán (2).epub")), f.read(QStringLiteral("a/uno.epub")));
    }

    // El mismo fichero en dos obras se copia una vez.
    void theSameFileTwice()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.write(QStringLiteral("a/otro/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const QList<qint64> ids = f.store->searchIds({}, SortOrder::Title);
        QCOMPARE(ids.size(), 2);
        const CopySummary summary = f.copy(f.kobo(), ids);
        QCOMPARE(summary.copied, 1);
        QCOMPARE(summary.already, 1);
    }

    // Uno vacío no es un libro: se copia otro, o se dice que no se ha podido leer.
    void emptyFilesAreNotCopied()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        f.write(QStringLiteral("a/uno.epub"), "");
        const CopySummary summary = f.copy(f.kobo(), { f.work(faro) });
        QCOMPARE(summary.copied, 0);
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().reason, Reason::ReadError);
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList());
    }

    void readOnlyReader()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const Device kobo = f.kobo();
        f.volumes.first().readOnly = true;
        QCOMPARE(f.copy(kobo, { f.work(faro) }).stop, Stop::NotWritable);
        // La carpeta no se puede crear, porque hay un fichero con su nombre.
        f.volumes.first().readOnly = false;
        f.write(QStringLiteral("ereader/Libros"), "no soy una carpeta");
        QCOMPARE(f.copy(kobo, { f.work(faro) }).stop, Stop::NotWritable);
        QCOMPARE(f.read(QStringLiteral("ereader/Libros")), QByteArray("no soy una carpeta"));
    }

    void failuresWhileWriting()
    {
        Fixture f;
        QList<qint64> ids;
        for (int i = 0; i < 5; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), simpleEpub(QStringLiteral("Libro %1").arg(i), nadal));
        f.scan();
        for (int i = 0; i < 5; ++i)
            ids << f.work(QStringLiteral("Libro %1").arg(i));
        QDir(f.dir.path()).mkpath(QStringLiteral("ereader/Libros"));
        const Device kobo = f.kobo();
        const QString folder = f.path(QStringLiteral("ereader/Libros"));
        const auto allowed = QFile::permissions(folder);
        QFile::setPermissions(folder, QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        const auto restore = qScopeGuard([&] { QFile::setPermissions(folder, allowed); });
        if (QFile probe(folder + QStringLiteral("/x")); probe.open(QIODevice::WriteOnly)) {
            probe.remove();
            QSKIP("aquí los permisos de la carpeta no impiden escribir");
        }
        const CopySummary one = f.copy(kobo, { ids.first() });
        QCOMPARE(one.stop, Stop::None);
        QCOMPARE(one.skipped.size(), 1);
        QCOMPARE(one.skipped.first().reason, Reason::WriteError);
        // Si fallan varios seguidos no se sigue hasta el final.
        const CopySummary many = f.copy(kobo, ids);
        QCOMPARE(many.stop, Stop::NotWritable);
        QCOMPARE(many.skipped.size(), 3);
        // Y si es que se ha desconectado, se dice.
        int asked = 0;
        const CopySummary gone = copyToDevice(*f.store, f.readers, kobo, ids,
            [&] { return asked++ == 0 ? f.volumes : QList<Volume>(); });
        QCOMPARE(gone.stop, Stop::Disconnected);
        QCOMPARE(gone.copied, 0);
    }

    void missingFilesAreReported()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.write(QStringLiteral("a/dos.epub"), simpleEpub(goleta, nadal));
        f.scan();
        QVERIFY(QFile::remove(f.path(QStringLiteral("a/uno.epub")))); // sin volver a escanear
        const CopySummary summary = f.copy(f.kobo(), { f.work(faro), f.work(goleta) });
        QCOMPARE(summary.copied, 1);
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().title, faro);
        QCOMPARE(summary.skipped.first().reason, Reason::Unavailable);
    }

    void cancellingLeavesNothingHalfDone()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran, noise(3'000'000)));
        f.scan();
        std::atomic<bool> cancel { false };
        const CopySummary summary
            = f.copy(f.kobo(), { f.work(faro) }, &cancel, [&](const CopyProgress &) { cancel = true; });
        QCOMPARE(summary.stop, Stop::Cancelled);
        QCOMPARE(summary.copied, 0);
        QCOMPARE(f.files(QStringLiteral("ereader")), QStringList());
    }

    // Desde la biblioteca, que es como lo pide la ventana.
    void throughTheLibrary()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, ferran));
        f.scan();
        const qint64 id = f.work(faro);
        const Device kobo = f.kobo();
        auto readers = std::make_shared<ReaderRegistry>();
        formats::registerAllFormats(*readers);
        Library library(f.path(QStringLiteral("datos/c.sqlite")), readers);
        Volume memory { f.path(QStringLiteral("a")), QStringLiteral("MEMORIA"), true };
        library.listVolumes = [volumes = QList<Volume> { memory } + f.volumes] { return volumes; };

        const SignalRecorder devices(&library, &Library::devicesReady);
        library.loadDevices();
        QVERIFY(devices.wait());
        const QList<Device> found = std::get<0>(devices.first());
        QCOMPARE(found.size(), 2);
        QCOMPARE(found[0].name, QStringLiteral("Kobo")); // el reconocido, delante
        QCOMPARE(found[1].name, QStringLiteral("MEMORIA"));

        const SignalRecorder done(&library, &Library::copyDone);
        library.copyToDevice({ id }, kobo);
        QVERIFY(done.wait());
        QCOMPARE(std::get<0>(done.first()).copied, 1);
        // Copiar no cambia el catálogo: no hay nada que deshacer.
        QVERIFY(!f.store->lastChange());
    }
};

QTEST_GUILESS_MAIN(TestCopy)
#include "tst_copy.moc"
