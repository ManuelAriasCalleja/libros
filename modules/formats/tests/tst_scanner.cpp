// El escáner sobre carpetas de verdad, con epubs hechos al vuelo.

#include "EpubBuilder.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/formats/Formats.hpp"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <chrono>
#include <thread>

using namespace libros;
using namespace libros::test;

namespace {

struct Fixture {
    QTemporaryDir dir;
    ReaderRegistry readers;
    std::unique_ptr<Store> store;
    Collection a;

    Fixture()
    {
        formats::registerAllFormats(readers);
        QDir(dir.path()).mkpath(QStringLiteral("a"));
        QDir(dir.path()).mkpath(QStringLiteral("b"));
        store = Store::open(dir.filePath(QStringLiteral("datos/c.sqlite")));
        a = store->addCollection(QStringLiteral("A"), dir.filePath(QStringLiteral("a")));
    }

    QString path(const QString &relative) const { return dir.filePath(relative); }

    void write(const QString &relative, const QByteArray &data) const
    {
        QDir().mkpath(QFileInfo(path(relative)).absolutePath());
        QFile f(path(relative));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }

    void rename(const QString &from, const QString &to) const
    {
        QDir().mkpath(QFileInfo(path(to)).absolutePath());
        QVERIFY2(QFile::rename(path(from), path(to)), qPrintable(from));
    }

    ScanSummary scan(qint64 id = 0)
    {
        Scanner::Options options;
        options.threads = 3;
        options.batchSize = 7;
        return Scanner(*store, readers, options).scan(id ? id : a.id);
    }

    QVariant scalar(const QString &sql, const QVariantList &values = {}) { return store->scalar(sql, values); }

    QString titleAt(const QString &relative)
    {
        return scalar(QStringLiteral("SELECT o.titulo FROM fichero f JOIN edicion e ON e.id = f.edicion "
                                     "JOIN obra o ON o.id = e.obra WHERE f.ruta = ? "
                                     "AND f.estado <> 'desaparecido'"),
            { relative })
            .toString();
    }

    QString stateOf(const QString &title)
    {
        return scalar(QStringLiteral("SELECT s.estado FROM obra o JOIN edicion e ON e.obra = o.id "
                                     "JOIN fichero_estado s ON s.edicion = e.id WHERE o.titulo = ?"),
            { title })
            .toString();
    }

    // Corrige un título como lo hará la interfaz en la fase 3.
    void correct(const QString &title, const QString &corrected)
    {
        const qint64 id = scalar(QStringLiteral("SELECT id FROM obra WHERE titulo = ?"), { title }).toLongLong();
        QVERIFY(id > 0);
        scalar(QStringLiteral("UPDATE obra SET titulo = ? WHERE id = ?"), { corrected, id });
        scalar(QStringLiteral("INSERT INTO correccion (obra, campo) VALUES (?, 'titulo')"), { id });
    }

    int works() { return scalar(QStringLiteral("SELECT count(*) FROM obra")).toInt(); }
};

QByteArray epub(const QString &title, const QByteArray &padding = {})
{
    return simpleEpub(title, QStringLiteral("Ana Pérez"), padding + title.toUtf8());
}

// Un lector que tarda, para que la cancelación llegue siempre a mitad.
class SlowReader : public FormatReader {
public:
    QString format() const override { return QStringLiteral("lento"); }
    QStringList extensions() const override { return { QStringLiteral("lento") }; }
    int version() const override { return 1; }
    bool extractsMetadata() const override { return true; }
    bool matchesSignature(const QByteArray &) const override { return true; }
    ReadResult read(QIODevice &) const override
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return {};
    }
};

// El contenido y las fechas de todo lo que hay en una carpeta.
QMap<QString, QString> snapshot(const QString &root)
{
    QMap<QString, QString> out;
    QDirIterator it(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        QFile f(it.filePath());
        const QByteArray data = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        out.insert(it.filePath(),
            QString::number(it.fileInfo().lastModified().toMSecsSinceEpoch()) + QLatin1Char('|')
                + QString::fromLatin1(data.toHex()));
    }
    return out;
}

} // namespace

class TestScanner : public QObject {
    Q_OBJECT

private slots:
    void firstScanFindsEverything()
    {
        Fixture f;
        for (int i = 0; i < 50; ++i)
            f.write(QStringLiteral("a/n%1/Libro %2.epub").arg(i % 5).arg(i), epub(QStringLiteral("Título %1").arg(i)));
        f.write(QStringLiteral("a/Ferrán, Julio - El autómata.pdf"), "%PDF-1.4 ...");
        f.write(QStringLiteral("a/portada.jpg"), "no es un libro");
        f.write(QStringLiteral("a/._basura.epub"), "de macOS");
        f.write(QStringLiteral("a/$RECYCLE.BIN/borrado.epub"), epub(QStringLiteral("Borrado")));
        const ScanSummary s = f.scan();
        QVERIFY(s.available);
        QCOMPARE(s.seen, 51);
        QCOMPARE(s.added, 51);
        QCOMPARE(f.works(), 51);
        QCOMPARE(search(*f.store, { QStringLiteral("titulo 7") }).total, 1);
        QCOMPARE(search(*f.store, { QStringLiteral("ferran automata") }).total, 1);
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void rescanWithoutChangesDoesNothing()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        const ScanSummary s = f.scan();
        QCOMPARE(s.seen, 1);
        QCOMPARE(s.added + s.updated + s.moved + s.missing, 0);
    }

    // E-11, I-6: ni contenido, ni fechas, ni ficheros nuevos.
    void scanNeverTouchesTheCollection()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/roto.epub"), "PK\x03\x04roto");
        f.write(QStringLiteral("a/copia.epub"), epub(QStringLiteral("Uno")));
        const auto before = snapshot(f.path(QStringLiteral("a")));
        f.scan();
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        auto after = snapshot(f.path(QStringLiteral("a")));
        after.remove(f.path(QStringLiteral("a/dos.epub")));
        QCOMPARE(after, before);
    }

    void modifiedFileKeepsItsIdentity()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Uno corregido"));
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno v2"), "más texto"));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos v2"), "más texto"));
        const ScanSummary s = f.scan();
        QCOMPARE(s.updated, 2);
        QCOMPARE(s.added, 0);
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Uno corregido")); // M-3
        QCOMPARE(f.titleAt(QStringLiteral("dos.epub")), QStringLiteral("Dos v2"));
        QCOMPARE(f.works(), 2);
    }

    void onlyTheDateChanged()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        QFile file(f.path(QStringLiteral("a/uno.epub")));
        QVERIFY(file.open(QIODevice::ReadWrite));
        file.setFileTime(QDateTime::currentDateTime().addDays(-30), QFileDevice::FileModificationTime);
        file.close();
        const ScanSummary s = f.scan();
        QCOMPARE(s.updated + s.added + s.missing, 0);
        QCOMPARE(f.scan().updated, 0);
    }

    void movedFileKeepsCorrections()
    {
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        f.rename(QStringLiteral("a/x/uno.epub"), QStringLiteral("a/y/otro nombre.epub"));
        const ScanSummary s = f.scan();
        QCOMPARE(s.moved, 1);
        QCOMPARE(s.added + s.missing, 0);
        QCOMPARE(f.titleAt(QStringLiteral("y/otro nombre.epub")), QStringLiteral("Corregido"));
        QCOMPARE(f.works(), 1);
    }

    // «Tomo 1» → «Tomo 2» → «Tomo 3»: cada corrección sigue a su contenido, no a la ruta.
    void chainOfRenames()
    {
        Fixture f;
        for (int i = 1; i <= 3; ++i) {
            // De distinto tamaño: un cambio se nota por el tamaño o por la fecha (E-3).
            f.write(QStringLiteral("a/tomo %1.epub").arg(i),
                epub(QStringLiteral("T%1").arg(i), QByteArray("0123456789abcdefghij").left(5 * i)));
        }
        f.scan();
        for (int i = 1; i <= 3; ++i)
            f.correct(QStringLiteral("T%1").arg(i), QStringLiteral("Corregido %1").arg(i));
        f.rename(QStringLiteral("a/tomo 3.epub"), QStringLiteral("a/tomo 4.epub"));
        f.rename(QStringLiteral("a/tomo 2.epub"), QStringLiteral("a/tomo 3.epub"));
        f.rename(QStringLiteral("a/tomo 1.epub"), QStringLiteral("a/tomo 2.epub"));
        f.scan();
        QCOMPARE(f.works(), 3);
        QCOMPARE(f.titleAt(QStringLiteral("tomo 2.epub")), QStringLiteral("Corregido 1"));
        QCOMPARE(f.titleAt(QStringLiteral("tomo 3.epub")), QStringLiteral("Corregido 2"));
        QCOMPARE(f.titleAt(QStringLiteral("tomo 4.epub")), QStringLiteral("Corregido 3"));
    }

    void swappedNames()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno"), "relleno"));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido 1"));
        f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("a/tmp"));
        f.rename(QStringLiteral("a/dos.epub"), QStringLiteral("a/uno.epub"));
        f.rename(QStringLiteral("a/tmp"), QStringLiteral("a/dos.epub"));
        f.scan();
        QCOMPARE(f.works(), 2);
        QCOMPARE(f.titleAt(QStringLiteral("dos.epub")), QStringLiteral("Corregido 1"));
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Dos"));
    }

    // Un libro movido encima de otro: el de debajo ha desaparecido, no se confunde con él.
    void movedOverAnother()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos"), "relleno"));
        f.scan();
        QFile::remove(f.path(QStringLiteral("a/uno.epub")));
        f.rename(QStringLiteral("a/dos.epub"), QStringLiteral("a/uno.epub"));
        const ScanSummary s = f.scan();
        QCOMPARE(s.moved, 1);
        QCOMPARE(s.missing, 1);
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Dos"));
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("desaparecido"));
    }

    void movedToAnotherCollection()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/autor/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        f.rename(QStringLiteral("a/autor/uno.epub"), QStringLiteral("b/uno.epub"));
        QVERIFY(QDir().rmdir(f.path(QStringLiteral("a/autor"))));
        // Se escanea B antes que A: A todavía cree tenerlo.
        const ScanSummary s = f.scan(b.id);
        QCOMPARE(s.moved, 1);
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Corregido"));
        QCOMPARE(f.scan().missing, 0);
        QCOMPARE(f.works(), 2);
    }

    void copyInAnotherCollectionIsNotAMove()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        f.write(QStringLiteral("b/uno.epub"), epub(QStringLiteral("Uno")));
        const ScanSummary s = f.scan(b.id);
        QCOMPARE(s.moved, 0);
        QCOMPARE(s.added, 1);
        // Los dos se marcan como duplicados exactos (E-6).
        QCOMPARE(f.store->exactDuplicates().size(), 1);
        QCOMPARE(f.store->exactDuplicates().first().size(), 2);
    }

    // Varios libros idénticos en dos colecciones: cada registro se mueve una vez, y solo si falta.
    void identicalBooksMovedToAnotherCollection()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        for (int i = 0; i < 5; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), epub(QStringLiteral("Uno")));
        f.scan();
        const QVariant before = f.scalar(QStringLiteral("SELECT group_concat(id) FROM (SELECT id FROM fichero ORDER BY id)"));
        for (int i = 0; i < 3; ++i)
            f.rename(QStringLiteral("a/%1.epub").arg(i), QStringLiteral("b/nuevo %1.epub").arg(i));
        const ScanSummary s = f.scan(b.id);
        QCOMPARE(s.moved, 3);
        QCOMPARE(s.added, 0);
        QCOMPARE(f.scan().missing, 0);
        // Son los mismos registros, y los dos que no se han movido siguen donde estaban.
        QCOMPARE(f.scalar(QStringLiteral("SELECT group_concat(id) FROM (SELECT id FROM fichero ORDER BY id)")), before);
        QCOMPARE(f.scalar(QStringLiteral("SELECT count(*) FROM fichero WHERE coleccion = ? AND estado = 'presente' "
                                         "AND ruta IN ('3.epub', '4.epub')"),
                     { f.a.id })
                     .toInt(),
            2);
        QCOMPARE(f.scalar(QStringLiteral("SELECT count(*) FROM fichero WHERE coleccion = ?"), { b.id }).toInt(), 3);
    }

    void identicalBooksMovedAndCopied()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        for (int i = 0; i < 2; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), epub(QStringLiteral("Uno")));
        f.scan();
        f.rename(QStringLiteral("a/0.epub"), QStringLiteral("b/0.epub"));
        f.write(QStringLiteral("b/1.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("b/2.epub"), epub(QStringLiteral("Uno")));
        const ScanSummary s = f.scan(b.id);
        QCOMPARE(s.moved, 1);
        QCOMPARE(s.added, 2);
        QCOMPARE(f.scan().missing, 0);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("presente"));
    }

    // Los que ya constaban como desaparecidos, en la misma o en otra vez.
    void identicalMissingBooksComeBackElsewhere()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        for (int i = 0; i < 3; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        for (int i = 0; i < 3; ++i)
            QVERIFY(QFile::remove(f.path(QStringLiteral("a/%1.epub").arg(i))));
        QCOMPARE(f.scan().missing, 3);
        // Que faltaban ya se sabía: da igual que ahora el disco de A no esté.
        f.rename(QStringLiteral("a"), QStringLiteral("disco"));
        f.write(QStringLiteral("b/x.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("b/y.epub"), epub(QStringLiteral("Uno")));
        const ScanSummary s = f.scan(b.id);
        QCOMPARE(s.moved, 2);
        QCOMPARE(s.added, 0);
        QCOMPARE(f.scalar(QStringLiteral("SELECT count(*) FROM fichero WHERE estado = 'desaparecido'")).toInt(), 1);
    }

    // No poder mirar no es que falte: con el disco de A sin montar, lo de B es una copia.
    void identicalBooksWithTheOtherDiskUnmounted_data()
    {
        QTest::addColumn<bool>("folderStays");
        QTest::newRow("queda la carpeta vacía") << true;
        QTest::newRow("no queda ni la carpeta") << false;
    }

    void identicalBooksWithTheOtherDiskUnmounted()
    {
        QFETCH(bool, folderStays);
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        for (int i = 0; i < 3; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), epub(QStringLiteral("Uno")));
        f.scan();
        f.rename(QStringLiteral("a"), QStringLiteral("disco"));
        if (folderStays)
            QDir(f.dir.path()).mkpath(QStringLiteral("a"));
        for (int i = 0; i < 3; ++i)
            f.write(QStringLiteral("b/%1.epub").arg(i), epub(QStringLiteral("Uno")));
        const ScanSummary s = f.scan(b.id);
        QCOMPARE(s.moved, 0);
        QCOMPARE(s.added, 3);
        // Y al volver a conectarlo, ahí están los de siempre.
        if (folderStays)
            QVERIFY(QDir().rmdir(f.path(QStringLiteral("a"))));
        f.rename(QStringLiteral("disco"), QStringLiteral("a"));
        QCOMPARE(f.scan().missing, 0);
        QCOMPARE(f.scalar(QStringLiteral("SELECT count(*) FROM fichero WHERE coleccion = ? AND estado = 'presente'"), { f.a.id })
                     .toInt(),
            3);
    }

    // El disco de A no estaba la última vez que se miró, pero ahora sí: se mira, y no se recuerda.
    void movedFromACollectionThatIsBack_data()
    {
        QTest::addColumn<bool>("folder");
        QTest::newRow("toda la colección") << false;
        QTest::newRow("una carpeta") << true;
    }

    void movedFromACollectionThatIsBack()
    {
        QFETCH(bool, folder);
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        if (folder) {
            const QFile::Permissions before = QFile::permissions(f.path(QStringLiteral("a/x")));
            QFile::setPermissions(f.path(QStringLiteral("a/x")), {});
            if (QDir(f.path(QStringLiteral("a/x"))).isReadable()) {
                QFile::setPermissions(f.path(QStringLiteral("a/x")), before);
                QSKIP("Aquí los permisos no impiden leer.");
            }
            f.scan();
            QFile::setPermissions(f.path(QStringLiteral("a/x")), before);
        } else {
            f.rename(QStringLiteral("a"), QStringLiteral("disco"));
            QVERIFY(!f.scan().available);
            f.rename(QStringLiteral("disco"), QStringLiteral("a"));
        }
        QCOMPARE(f.stateOf(QStringLiteral("Corregido")), QStringLiteral("no disponible"));
        f.rename(QStringLiteral("a/x/uno.epub"), QStringLiteral("b/uno.epub"));
        QCOMPARE(f.scan(b.id).moved, 1);
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Corregido"));
        QCOMPARE(f.scan().missing, 0);
    }

    // Si mientras se escanea vuelve uno que faltaba, ese ya no se ha movido.
    void identicalBookBackDuringTheScan()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/queda.epub"), epub(QStringLiteral("Queda")));
        for (int i = 0; i < 20; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), epub(QStringLiteral("Uno")));
        f.scan();
        f.rename(QStringLiteral("a/19.epub"), QStringLiteral("guardado.epub"));
        f.rename(QStringLiteral("a/18.epub"), QStringLiteral("guardado 2.epub"));
        for (int i = 0; i < 10; ++i)
            f.write(QStringLiteral("b/%1.epub").arg(i), epub(QStringLiteral("Uno")));
        bool back = false;
        Scanner::Options options;
        options.threads = 1;
        options.batchSize = 1;
        const ScanSummary s = Scanner(*f.store, f.readers, options).scan(b.id, nullptr, [&](const ScanProgress &progress) {
            if (progress.stage == ScanProgress::Stage::Reading && progress.done == 1 && !back) {
                back = true;
                f.rename(QStringLiteral("guardado.epub"), QStringLiteral("a/19.epub"));
                f.rename(QStringLiteral("guardado 2.epub"), QStringLiteral("a/18.epub"));
            }
        });
        QVERIFY(back);
        QCOMPARE(s.moved, 1);
        QCOMPARE(s.added, 9);
    }

    // Cada fichero nuevo se compara con los que tienen su huella: que muchos idénticos no lo hagan eterno.
    void manyIdenticalFilesInTwoCollections()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        for (int i = 0; i < 2000; ++i) {
            f.write(QStringLiteral("a/Nadal %1, Eva - Viaje %2.txt").arg(i % 97).arg(i), "hola");
            f.write(QStringLiteral("b/Nadal %1, Eva - Viaje %2.txt").arg(i % 97).arg(i), "hola");
        }
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(f.scan().added, 2000);
        QCOMPARE(f.scan(b.id).added, 2000);
        QVERIFY2(timer.elapsed() < 20000, qPrintable(QStringLiteral("%1 ms").arg(timer.elapsed())));
    }

    void fullHashOnlyWhenNeeded()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.write(QStringLiteral("a/copia.epub"), epub(QStringLiteral("Uno")));
        const ScanSummary s = f.scan();
        QCOMPARE(s.hashed, 2); // los dos iguales; «Dos» no hace falta
        QCOMPARE(f.store->exactDuplicates().size(), 1);
    }

    void disappearedAndBack()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("fuera.epub"));
        QCOMPARE(f.scan().missing, 1);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("desaparecido"));
        QCOMPARE(search(*f.store, { QStringLiteral("uno") }).total, 0);
        QCOMPARE(f.scan().missing, 0); // ya se sabía
        f.rename(QStringLiteral("fuera.epub"), QStringLiteral("a/vuelve.epub"));
        QCOMPARE(f.scan().moved, 1);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("presente"));
        QCOMPARE(f.works(), 2);
    }

    void unavailableRootKeepsTheBooks()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        f.rename(QStringLiteral("a"), QStringLiteral("desconectado"));
        ScanSummary s = f.scan();
        QVERIFY(!s.available);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("no disponible"));
        QCOMPARE(search(*f.store, { QStringLiteral("uno") }).total, 1);
        // El punto de montaje existe, pero vacío.
        QDir(f.dir.path()).mkpath(QStringLiteral("a"));
        s = f.scan();
        QVERIFY(!s.available);
        QCOMPARE(s.missing, 0);
        QDir().rmdir(f.path(QStringLiteral("a")));
        f.rename(QStringLiteral("desconectado"), QStringLiteral("a"));
        QVERIFY(f.scan().available);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("presente"));
    }

#ifdef Q_OS_UNIX
    void unreadableFolderIsNotDeletion()
    {
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        const QString folder = f.path(QStringLiteral("a/x"));
        QFile::setPermissions(folder, QFileDevice::Permissions());
        if (QDir(folder).isReadable())
            QSKIP("el usuario de las pruebas puede leerlo todo");
        const ScanSummary s = f.scan();
        QCOMPARE(s.missing, 0);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("no disponible"));
        QCOMPARE(f.store->issues().size(), 1);
        QFile::setPermissions(folder, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        f.scan();
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("presente"));
        QCOMPARE(f.store->issues().size(), 0);
    }

    void unreadableFileIsRetried()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        const QString file = f.path(QStringLiteral("a/uno.epub"));
        QFile::setPermissions(file, QFileDevice::Permissions());
        if (QFileInfo(file).isReadable())
            QSKIP("el usuario de las pruebas puede leerlo todo");
        QCOMPARE(f.scan().unreadable, 1);
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("uno")); // del nombre
        QFile::setPermissions(file, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Uno"));
        QCOMPARE(f.store->issues().size(), 0);
        QCOMPARE(f.works(), 1);
    }

    void namesThatDifferOnlyInCase()
    {
        Fixture f;
        f.write(QStringLiteral("a/Uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.scan();
        QCOMPARE(f.works(), 1);
        QCOMPARE(f.store->issues().size(), 1);
        QCOMPARE(f.store->issues().first().type, IssueType::NameClash);
    }

    void linksToFoldersAreNotFollowed()
    {
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        QVERIFY(QFile::link(f.path(QStringLiteral("a")), f.path(QStringLiteral("a/x/bucle"))));
        QCOMPARE(f.scan().seen, 1);
    }

    void decomposedNamesCanBeOpened()
    {
        Fixture f;
        f.write(QStringLiteral("a/Edición.epub"), epub(QStringLiteral("Uno")));
        QCOMPARE(f.scan().unreadable, 0);
        QCOMPARE(f.titleAt(QStringLiteral("Edición.epub")), QStringLiteral("Uno"));
        QCOMPARE(f.scan().updated, 0);
    }
#endif

    void badFilesGoToTheReport()
    {
        Fixture f;
        f.write(QStringLiteral("a/vacio.epub"), QByteArray());
        f.write(QStringLiteral("a/roto.epub"), "PK\x03\x04" + QByteArray(200, 'x'));
        f.write(QStringLiteral("a/texto.epub"), "hola");
        f.write(QStringLiteral("a/Ana Pérez - Es un pdf.epub"), "%PDF-1.4");
        f.write(QStringLiteral("a/bueno.epub"), epub(QStringLiteral("Bueno")));
        const ScanSummary s = f.scan();
        QCOMPARE(s.added, 5);
        QCOMPARE(s.unreadable, 3);
        const QList<Issue> issues = f.store->issues(f.a.id);
        QMap<QString, IssueType> byPath;
        for (const Issue &i : issues)
            byPath.insert(i.path, i.type);
        QCOMPARE(byPath.value(QStringLiteral("vacio.epub")), IssueType::Empty);
        QCOMPARE(byPath.value(QStringLiteral("roto.epub")), IssueType::Corrupt);
        QCOMPARE(byPath.value(QStringLiteral("texto.epub")), IssueType::WrongFormat);
        QCOMPARE(byPath.value(QStringLiteral("Ana Pérez - Es un pdf.epub")), IssueType::WrongFormat);
        QCOMPARE(issues.size(), 4);
        QCOMPARE(f.stateOf(QStringLiteral("vacio")), QStringLiteral("ilegible"));
        QCOMPARE(f.scan().updated, 0); // no se vuelven a leer si no cambian
        // Al arreglarlo, la incidencia desaparece.
        f.write(QStringLiteral("a/roto.epub"), epub(QStringLiteral("Arreglado")));
        f.scan();
        QCOMPARE(f.store->issues().size(), 3);
        QCOMPARE(f.titleAt(QStringLiteral("roto.epub")), QStringLiteral("Arreglado"));
    }

    void damagedFileKeepsWhatWasKnown()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        f.write(QStringLiteral("a/uno.epub"), "PK\x03\x04" + QByteArray(300, 'x'));
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Uno"));
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("ilegible"));
    }

    void incompleteMetadataComesFromTheName()
    {
        Fixture f;
        EpubOptions o;
        o.metadata = "<dc:title>Con título</dc:title><dc:creator>Desconocido</dc:creator>";
        f.write(QStringLiteral("a/Pérez, Ana/Con título.epub"), makeEpub(o));
        f.scan();
        const qint64 id = f.scalar(QStringLiteral("SELECT id FROM obra")).toLongLong();
        const auto book = f.store->book(id);
        QVERIFY(book->incomplete);
        QCOMPARE(book->title, QStringLiteral("Con título"));
        QCOMPARE(book->authors, QStringList { QStringLiteral("Ana Pérez") });
    }

    // Los epub se leen antes que los PDF, y lo que se aprende de ellos sirve para interpretar
    // los nombres de los otros.
    void knownAuthorsHelpWithNames()
    {
        Fixture f;
        f.write(QStringLiteral("a/1.epub"), simpleEpub(QStringLiteral("Otra"), QStringLiteral("Zoe Conocida")));
        f.write(QStringLiteral("a/Zoe Conocida - Los faroleros.pdf"), "%PDF-1.4");
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("Zoe Conocida - Los faroleros.pdf")), QStringLiteral("Los faroleros"));
    }

    void cancelledScanResumes()
    {
        Fixture f;
        for (int i = 0; i < 120; ++i)
            f.write(QStringLiteral("a/%1.lento").arg(i), QByteArray::number(i));
        f.readers.add(std::make_unique<SlowReader>());
        std::atomic<bool> cancel { false };
        Scanner::Options options;
        options.threads = 2;
        options.batchSize = 10;
        Scanner scanner(*f.store, f.readers, options);
        const ScanSummary first = scanner.scan(f.a.id, &cancel, [&](const ScanProgress &p) {
            if (p.stage == ScanProgress::Stage::Reading && p.done >= 20)
                cancel = true;
        });
        QVERIFY(first.cancelled);
        QVERIFY(first.added >= 20 && first.added < 120);
        QCOMPARE(first.missing, 0);
        QVERIFY(f.store->integrityProblems().isEmpty());
        const ScanSummary second = f.scan();
        QCOMPARE(first.added + second.added, 120);
        QCOMPARE(f.works(), 120);
    }

    void cancelBeforeMovesLosesNothing()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("a/tres.epub"));
        std::atomic<bool> cancel { true };
        Scanner(*f.store, f.readers).scan(f.a.id, &cancel);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("presente"));
        QCOMPARE(f.scan().moved, 1);
    }

    // Dos conexiones a la vez: se puede buscar mientras se escanea (NF-7).
    void searchWhileScanning()
    {
        Fixture f;
        for (int i = 0; i < 60; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), epub(QStringLiteral("T%1").arg(i)));
        auto reader = Store::open(f.store->path());
        qint64 seenWhile = 0;
        Scanner::Options options;
        options.batchSize = 10;
        Scanner(*f.store, f.readers, options).scan(f.a.id, nullptr, [&](const ScanProgress &p) {
            if (p.stage == ScanProgress::Stage::Reading)
                seenWhile = std::max(seenWhile, search(*reader, {}).total);
        });
        QCOMPARE(seenWhile, 60);
    }

    void newReaderVersionRereads()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        f.scalar(QStringLiteral("UPDATE fichero SET version_lector = 0"));
        QCOMPARE(f.scan().updated, 1);
        QCOMPARE(f.scan().updated, 0);
    }

    void movingTheRootKeepsEverything()
    {
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        f.rename(QStringLiteral("a"), QStringLiteral("disco nuevo"));
        f.store->setCollectionRoot(f.a.id, f.path(QStringLiteral("disco nuevo")));
        const ScanSummary s = f.scan();
        QCOMPARE(s.seen, 1);
        QCOMPARE(s.added + s.updated + s.moved + s.missing, 0);
    }
};

QTEST_GUILESS_MAIN(TestScanner)
#include "tst_scanner.moc"
