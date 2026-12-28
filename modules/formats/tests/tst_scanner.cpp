// El escáner sobre carpetas de verdad, con epubs hechos al vuelo.

#include "../../core/tests/TimeLimit.hpp"
#include "EpubBuilder.hpp"
#include "libros/DirectoryWalker.hpp"
#include "libros/Errors.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/formats/Formats.hpp"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <thread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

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

// Para hacer algo entre el recorrido de las carpetas y la lectura de los ficheros.
class OpenHook : public MetadataSource {
public:
    explicit OpenHook(std::function<void()> action)
        : action_(std::move(action))
    {
    }
    QString id() const override { return QStringLiteral("gancho"); }
    bool isSidecar(const QString &) const override { return false; }
    std::unique_ptr<ExternalMetadata> open(const QString &, const WalkResult &) const override
    {
        class Nothing : public ExternalMetadata {
            quint64 signature(const QString &) const override { return 0; }
            std::optional<BookMetadata> metadata(const QString &, bool &) const override { return std::nullopt; }
            QStringList unreadable() const override { return {}; }
        };
        action_();
        return std::make_unique<Nothing>();
    }

private:
    std::function<void()> action_;
};

// Deja un fichero o una carpeta sin permisos mientras dure. `worked` dice si aquí sirve de algo: ni en
// Windows ni siendo el administrador lo hace.
class Locked {
public:
    Locked(const QString &path, QFile::Permissions left = {})
        : path_(path)
        , before_(QFile::permissions(path))
    {
        QFile::setPermissions(path_, left);
        worked = left == QFile::Permissions() ? !QFileInfo(path_).isReadable() : !QFileInfo(path_).isExecutable();
    }
    ~Locked() { QFile::setPermissions(path_, before_); }
    bool worked = false;

private:
    QString path_;
    QFile::Permissions before_;
};

#define LOCK(name, ...) \
    auto name = std::make_unique<Locked>(__VA_ARGS__); \
    if (!name->worked) \
        QSKIP("Aquí los permisos no impiden leer.")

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

    // --- No poder mirar no es que falte ---

    // Movido, y justo en ese escaneo no se puede abrir: al poder, es el de siempre.
    void movedWhileItCouldNotBeRead()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("a/x/uno.epub"));
        {
            LOCK(lock, f.path(QStringLiteral("a/x/uno.epub")));
            f.scan();
        }
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("x/uno.epub")), QStringLiteral("Corregido"));
        QCOMPARE(f.works(), 2); // el que se dio de alta mientras tanto, sin nada que guardar, ya no está
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // Pero si mientras tanto se ha corregido el que no se podía leer, eso tampoco se pierde.
    void correctedWhileItCouldNotBeRead()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("a/x/dos.epub"));
        {
            LOCK(lock, f.path(QStringLiteral("a/x/dos.epub")));
            f.scan();
        }
        f.correct(QStringLiteral("dos"), QStringLiteral("Puesto a mano"));
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("x/dos.epub")), QStringLiteral("Puesto a mano"));
    }

    // El disco se va después de recorrerlo y antes de leer: no se toca nada.
    void diskLostBeforeReading()
    {
        Fixture f;
        for (int i = 0; i < 10; ++i)
            f.write(QStringLiteral("a/vieja/%1.epub").arg(i), epub(QStringLiteral("T%1").arg(i)));
        f.scan();
        for (int i = 0; i < 10; ++i)
            f.correct(QStringLiteral("T%1").arg(i), QStringLiteral("Corregido %1").arg(i));
        f.rename(QStringLiteral("a/vieja"), QStringLiteral("a/nueva"));
        bool on = true;
        f.readers.addSource(std::make_unique<OpenHook>([&] {
            if (on) {
                f.rename(QStringLiteral("a"), QStringLiteral("desconectado"));
                QDir(f.dir.path()).mkpath(QStringLiteral("a")); // el punto de montaje se queda
            }
        }));
        QVERIFY(!f.scan().available);
        on = false;
        QVERIFY(QDir().rmdir(f.path(QStringLiteral("a"))));
        f.rename(QStringLiteral("desconectado"), QStringLiteral("a"));
        QCOMPARE(f.scan().moved, 10);
        for (int i = 0; i < 10; ++i)
            QCOMPARE(f.titleAt(QStringLiteral("nueva/%1.epub").arg(i)), QStringLiteral("Corregido %1").arg(i));
        QCOMPARE(f.works(), 10);
    }

    // O mientras se recorre, y lo que queda en su sitio es una carpeta vacía o con otra cosa.
    void diskLostWhileWalking_data()
    {
        QTest::addColumn<bool>("other");
        QTest::newRow("queda vacía") << false;
        QTest::newRow("queda otra cosa") << true;
    }

    void diskLostWhileWalking()
    {
        QFETCH(bool, other);
        Fixture f;
        for (int i = 0; i < 1200; ++i)
            f.write(QStringLiteral("a/%1.txt").arg(i), QByteArray::number(i));
        f.scan();
        bool lost = false;
        const ScanSummary s = Scanner(*f.store, f.readers).scan(f.a.id, nullptr, [&](const ScanProgress &p) {
            if (p.stage == ScanProgress::Stage::Walking && p.done == 500 && !lost) {
                lost = QDir(f.dir.path()).rename(QStringLiteral("a"), QStringLiteral("disco"));
                QDir(f.dir.path()).mkpath(QStringLiteral("a"));
                if (other && lost)
                    f.write(QStringLiteral("a/otra cosa.txt"), "x");
            }
        });
#ifdef Q_OS_WIN
        if (!lost)
            QSKIP("Aquí no se puede mover una carpeta que se está leyendo.");
#endif
        QVERIFY(lost);
        QVERIFY(!s.available);
        QCOMPARE(s.missing, 0);
        QCOMPARE(f.scalar(QStringLiteral("SELECT count(*) FROM fichero WHERE estado = 'desaparecido'")).toInt(), 0);
    }

    // Una carpeta que se deja listar pero no entrar: se ven los nombres, y nada más.
    void listableButNotSearchable_data()
    {
        QTest::addColumn<QString>("folder");
        QTest::newRow("una carpeta") << QStringLiteral("a/x");
        QTest::newRow("la raíz") << QStringLiteral("a");
    }

    void listableButNotSearchable()
    {
        QFETCH(QString, folder);
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/x/y/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        {
            LOCK(lock, f.path(folder), QFile::ReadOwner | QFile::ReadUser);
            QCOMPARE(f.scan().missing, 0);
            QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("no disponible"));
            QCOMPARE(f.stateOf(QStringLiteral("Dos")), QStringLiteral("no disponible"));
        }
        f.scan();
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("presente"));
    }

#ifdef Q_OS_UNIX
    // Un enlace a un libro de otro disco, que no está montado.
    void linkToAnUnmountedDisk()
    {
        Fixture f;
        f.write(QStringLiteral("disco/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        QVERIFY(QFile::link(f.path(QStringLiteral("disco/uno.epub")), f.path(QStringLiteral("a/uno.epub"))));
        f.scan();
        f.rename(QStringLiteral("disco"), QStringLiteral("fuera"));
        QCOMPARE(f.scan().missing, 0);
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("no disponible"));
        f.rename(QStringLiteral("fuera"), QStringLiteral("disco"));
        f.scan();
        QCOMPARE(f.stateOf(QStringLiteral("Uno")), QStringLiteral("presente"));
    }
#endif

    // Con su carpeta sin poder mirarse, una copia no se queda con su identidad.
    void aCopyWhileTheFolderCannotBeRead()
    {
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        f.write(QStringLiteral("a/copia/uno.epub"), epub(QStringLiteral("Uno")));
        {
            LOCK(lock, f.path(QStringLiteral("a/x")));
            const ScanSummary s = f.scan();
            QCOMPARE(s.moved, 0);
            QCOMPARE(s.added, 1);
        }
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("x/uno.epub")), QStringLiteral("Corregido"));
    }

    // Sale de una carpeta cuando no se puede mirar en ella: al poder, se ve que es el mismo.
    void movedOutOfAFolderThatCouldNotBeRead_data()
    {
        QTest::addColumn<bool>("touched");
        QTest::newRow("sin tocar") << false;
        QTest::newRow("corregido mientras tanto") << true;
    }

    void movedOutOfAFolderThatCouldNotBeRead()
    {
        QFETCH(bool, touched);
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/x/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        f.rename(QStringLiteral("a/x/uno.epub"), QStringLiteral("a/y/uno.epub"));
        {
            LOCK(lock, f.path(QStringLiteral("a/x")));
            QCOMPARE(f.scan().added, 1);
        }
        if (touched)
            f.correct(QStringLiteral("Uno"), QStringLiteral("Puesto después"));
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("y/uno.epub")), touched ? QStringLiteral("Puesto después") : QStringLiteral("Corregido"));
        QCOMPARE(f.works(), touched ? 3 : 2);
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // Marcado como desaparecido por error: si está en su sitio, una copia en otra colección es una copia.
    void missingByMistakeIsNotStolen()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("fuera.epub"));
        f.scan();
        f.rename(QStringLiteral("fuera.epub"), QStringLiteral("a/uno.epub")); // ha vuelto, y no se ha escaneado
        f.write(QStringLiteral("b/uno.epub"), epub(QStringLiteral("Uno")));
        QCOMPARE(f.scan(b.id).moved, 0);
        f.scan();
        QCOMPARE(f.scalar(QStringLiteral("SELECT o.titulo FROM fichero f JOIN edicion e ON e.id = f.edicion JOIN obra o ON o.id = e.obra "
                                         "WHERE f.coleccion = ? AND f.ruta = 'uno.epub' AND f.estado = 'presente'"),
                     { f.a.id })
                     .toString(),
            QStringLiteral("Corregido"));
    }

    // --- La identidad es la huella ---

    // Cambiado e ilegible en el mismo escaneo: la huella vieja no se queda como si fuera la nueva.
    void changedWhileItCouldNotBeRead()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.correct(QStringLiteral("Uno"), QStringLiteral("Corregido"));
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno"), "versión nueva, más larga"));
        {
            LOCK(lock, f.path(QStringLiteral("a/uno.epub")));
            f.scan();
        }
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("uno.epub")), QStringLiteral("Corregido"));
        f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("a/otro nombre.epub"));
        QCOMPARE(f.scan().moved, 1);
        QCOMPARE(f.titleAt(QStringLiteral("otro nombre.epub")), QStringLiteral("Corregido"));
    }

    void chainOfRenamesWithOneUnreadable()
    {
        Fixture f;
        f.write(QStringLiteral("a/tomo 1.epub"), epub(QStringLiteral("A")));
        f.write(QStringLiteral("a/tomo 2.epub"), epub(QStringLiteral("B"), "xxxxxxxxxxxx"));
        f.scan();
        f.correct(QStringLiteral("A"), QStringLiteral("Corregido A"));
        f.correct(QStringLiteral("B"), QStringLiteral("Corregido B"));
        f.rename(QStringLiteral("a/tomo 2.epub"), QStringLiteral("a/tomo 3.epub"));
        f.rename(QStringLiteral("a/tomo 1.epub"), QStringLiteral("a/tomo 2.epub"));
        {
            LOCK(lock, f.path(QStringLiteral("a/tomo 2.epub")));
            f.scan();
        }
        f.scan();
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("tomo 2.epub")), QStringLiteral("Corregido A"));
        QCOMPARE(f.titleAt(QStringLiteral("tomo 3.epub")), QStringLiteral("Corregido B"));
    }

    // Los vacíos no tienen contenido que los identifique: dos descargas fallidas no son el mismo libro.
    void emptyFilesAreNotTheSameBook()
    {
        Fixture f;
        f.write(QStringLiteral("a/queda.epub"), epub(QStringLiteral("Queda")));
        f.write(QStringLiteral("a/faro.epub"), epub(QStringLiteral("Faro")));
        f.scan();
        f.correct(QStringLiteral("Faro"), QStringLiteral("Faro corregido"));
        f.write(QStringLiteral("a/faro.epub"), "");
        f.scan();
        QVERIFY(QFile::remove(f.path(QStringLiteral("a/faro.epub"))));
        f.write(QStringLiteral("a/niebla.epub"), "");
        QCOMPARE(f.scan().moved, 0);
        f.write(QStringLiteral("a/niebla.epub"), epub(QStringLiteral("Niebla")));
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("niebla.epub")), QStringLiteral("Niebla"));
        // Y el de verdad, si vuelve, es el de siempre.
        f.write(QStringLiteral("a/faro.epub"), epub(QStringLiteral("Faro")));
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("faro.epub")), QStringLiteral("Faro corregido"));
    }

    // Vacío un momento, y vuelve a tener lo suyo en el mismo sitio.
    void emptiedAndBack()
    {
        Fixture f;
        f.write(QStringLiteral("a/faro.epub"), epub(QStringLiteral("Faro")));
        f.scan();
        f.correct(QStringLiteral("Faro"), QStringLiteral("Faro corregido"));
        f.write(QStringLiteral("a/faro.epub"), "");
        f.scan();
        QCOMPARE(f.stateOf(QStringLiteral("Faro corregido")), QStringLiteral("ilegible"));
        QCOMPARE(f.scan().updated, 0); // y no se dice en cada escaneo que ha cambiado
        f.write(QStringLiteral("a/faro.epub"), epub(QStringLiteral("Faro")));
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("faro.epub")), QStringLiteral("Faro corregido"));
        QCOMPARE(f.stateOf(QStringLiteral("Faro corregido")), QStringLiteral("presente"));
        QCOMPARE(f.store->issues().size(), 0);
    }

    // De dos que solo se distinguen en mayúsculas, el de siempre es el que se llama igual.
    void theOneAlreadyKnownWinsAClash()
    {
        Fixture f;
        f.write(QStringLiteral("a/el faro.epub"), epub(QStringLiteral("Faro")));
        f.scan();
        f.correct(QStringLiteral("Faro"), QStringLiteral("Faro corregido"));
        f.write(QStringLiteral("a/EL FARO.epub"), epub(QStringLiteral("Otro distinto"), "relleno"));
        if (QDir(f.path(QStringLiteral("a"))).entryList(QDir::Files).size() < 2)
            QSKIP("Este sistema no distingue mayúsculas.");
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("el faro.epub")), QStringLiteral("Faro corregido"));
        f.rename(QStringLiteral("a/EL FARO.epub"), QStringLiteral("a/otro.epub"));
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("el faro.epub")), QStringLiteral("Faro corregido"));
        QCOMPARE(f.titleAt(QStringLiteral("otro.epub")), QStringLiteral("Otro distinto"));
    }

    // Entre varios registros con el mismo contenido, el que se acaba de mover es el que estaba hasta
    // ahora, y no uno que desapareció hace tiempo.
    void theRecentOneIsTheMovedOne_data()
    {
        QTest::addColumn<bool>("elsewhere");
        QTest::newRow("en la misma colección") << false;
        QTest::newRow("llega de otra") << true;
    }

    void theRecentOneIsTheMovedOne()
    {
        QFETCH(bool, elsewhere);
        // Varias veces: antes dependía del orden de una tabla.
        for (int round = 0; round < 8; ++round) {
            Fixture f;
            const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
            f.write(QStringLiteral("a/queda.epub"), epub(QStringLiteral("Queda")));
            f.write(QStringLiteral("b/queda.epub"), epub(QStringLiteral("Queda B"), "b"));
            const QString home = elsewhere ? QStringLiteral("b/") : QStringLiteral("a/");
            for (int i = 0; i < 6; ++i)
                f.write(QStringLiteral("a/copia %1.epub").arg(i), epub(QStringLiteral("Uno")));
            f.write(home + QStringLiteral("bueno.epub"), epub(QStringLiteral("Uno")));
            f.scan();
            f.scan(b.id);
            for (int i = 0; i < 6; ++i)
                QVERIFY(QFile::remove(f.path(QStringLiteral("a/copia %1.epub").arg(i))));
            f.scan();
            const qint64 work = f.scalar(QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion "
                                                        "WHERE f.ruta = 'bueno.epub'"))
                                    .toLongLong();
            f.scalar(QStringLiteral("UPDATE obra SET titulo = 'Corregido' WHERE id = ?"), { work });
            f.scalar(QStringLiteral("INSERT INTO correccion (obra, campo) VALUES (?, 'titulo')"), { work });
            f.rename(home + QStringLiteral("bueno.epub"), QStringLiteral("a/x/otro nombre.epub"));
            f.scan();
            QCOMPARE(f.titleAt(QStringLiteral("x/otro nombre.epub")), QStringLiteral("Corregido"));
        }
    }

    // --- Entre dos colecciones ---

    void swappedBetweenCollections()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/libro.epub"), epub(QStringLiteral("Faro")));
        f.write(QStringLiteral("b/libro.epub"), epub(QStringLiteral("Niebla"), "relleno"));
        f.scan();
        f.scan(b.id);
        f.correct(QStringLiteral("Faro"), QStringLiteral("Faro corregido"));
        f.correct(QStringLiteral("Niebla"), QStringLiteral("Niebla corregido"));
        f.rename(QStringLiteral("a/libro.epub"), QStringLiteral("tmp"));
        f.rename(QStringLiteral("b/libro.epub"), QStringLiteral("a/libro.epub"));
        f.rename(QStringLiteral("tmp"), QStringLiteral("b/libro.epub"));
        f.scan();
        f.scan(b.id);
        f.scan();
        const auto in = [&](qint64 collection) {
            return f.scalar(QStringLiteral("SELECT o.titulo FROM fichero f JOIN edicion e ON e.id = f.edicion "
                                           "JOIN obra o ON o.id = e.obra WHERE f.coleccion = ? AND f.estado = 'presente'"),
                               { collection })
                .toString();
        };
        QCOMPARE(in(f.a.id), QStringLiteral("Niebla corregido"));
        QCOMPARE(in(b.id), QStringLiteral("Faro corregido"));
        QCOMPARE(f.works(), 2);
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void movedOverAnotherOfAnotherCollection_data()
    {
        QTest::addColumn<bool>("destinationFirst");
        QTest::newRow("primero el origen") << false;
        QTest::newRow("primero el destino") << true;
    }

    void movedOverAnotherOfAnotherCollection()
    {
        QFETCH(bool, destinationFirst);
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/libro.epub"), epub(QStringLiteral("Faro")));
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.write(QStringLiteral("b/libro.epub"), epub(QStringLiteral("Niebla"), "relleno relleno"));
        f.scan();
        f.scan(b.id);
        f.correct(QStringLiteral("Faro"), QStringLiteral("Faro corregido"));
        f.correct(QStringLiteral("Niebla"), QStringLiteral("Niebla corregido"));
        QVERIFY(QFile::remove(f.path(QStringLiteral("b/libro.epub"))));
        f.rename(QStringLiteral("a/libro.epub"), QStringLiteral("b/libro.epub"));
        if (!destinationFirst)
            f.scan();
        f.scan(b.id);
        f.scan();
        f.scan(b.id);
        QCOMPARE(f.titleAt(QStringLiteral("libro.epub")), QStringLiteral("Faro corregido"));
        QCOMPARE(f.stateOf(QStringLiteral("Niebla corregido")), QStringLiteral("desaparecido"));
    }

    // Se mueve a B y en su sitio se guarda otro antes de escanear A.
    void movedAndItsPlaceReused()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        f.write(QStringLiteral("a/libro.epub"), epub(QStringLiteral("Faro")));
        f.scan();
        f.correct(QStringLiteral("Faro"), QStringLiteral("Faro corregido"));
        f.rename(QStringLiteral("a/libro.epub"), QStringLiteral("b/nuevo.epub"));
        f.write(QStringLiteral("a/libro.epub"), epub(QStringLiteral("Niebla"), "otro libro"));
        f.scan(b.id);
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("nuevo.epub")), QStringLiteral("Faro corregido"));
        QCOMPARE(f.titleAt(QStringLiteral("libro.epub")), QStringLiteral("Niebla"));
    }

    // Moviendo a otro disco, el programa se abre a media copia.
    void scannedWhileBeingCopied()
    {
        Fixture f;
        const Collection b = f.store->addCollection(QStringLiteral("B"), f.path(QStringLiteral("b")));
        const QByteArray whole = epub(QStringLiteral("Faro"), QByteArray(5000, 'z'));
        f.write(QStringLiteral("a/libro.epub"), whole);
        f.write(QStringLiteral("a/otro.epub"), epub(QStringLiteral("Otro")));
        f.scan();
        f.correct(QStringLiteral("Faro"), QStringLiteral("Faro corregido"));
        f.write(QStringLiteral("b/libro.epub"), whole.left(whole.size() / 2));
        f.scan(b.id);
        f.write(QStringLiteral("b/libro.epub"), whole);
        QVERIFY(QFile::remove(f.path(QStringLiteral("a/libro.epub"))));
        f.scan(b.id);
        f.scan();
        QCOMPARE(f.titleAt(QStringLiteral("libro.epub")), QStringLiteral("Faro corregido"));
    }

    // --- Dos programas ---

    void twoProgramsDoNotScanAtOnce()
    {
        Fixture f;
        for (int i = 0; i < 60; ++i)
            f.write(QStringLiteral("a/%1.epub").arg(i), epub(QStringLiteral("T%1").arg(i)));
        bool tried = false;
        Scanner::Options o;
        o.batchSize = 10;
        o.threads = 1;
        const ScanSummary s = Scanner(*f.store, f.readers, o).scan(f.a.id, nullptr, [&](const ScanProgress &p) {
            if (p.stage != ScanProgress::Stage::Reading || tried)
                return;
            tried = true;
            auto other = Store::open(f.store->path());
            QVERIFY(Scanner(*other, f.readers, o).scan(f.a.id).busy);
            // Ni se le quita la colección de debajo.
            bool refused = false;
            try {
                other->removeCollection(f.a.id);
            } catch (const Error &e) {
                refused = e.kind() == Error::Kind::Busy;
            }
            QVERIFY(refused);
        });
        QVERIFY(tried && !s.busy);
        QCOMPARE(f.works(), 60);
        QVERIFY(!f.scan().busy);
    }

    // --- Otras cosas que estaban mal ---

    void fullHashForgottenWhenTheDateChanges()
    {
        Fixture f;
        QByteArray t(300000, 'a');
        f.write(QStringLiteral("a/uno.txt"), t);
        f.write(QStringLiteral("a/dos.txt"), t);
        f.scan();
        QCOMPARE(f.store->exactDuplicates().size(), 1);
        t[150000] = 'b'; // en el centro: ni el tamaño ni la huella rápida cambian
        QTest::qSleep(20);
        f.write(QStringLiteral("a/uno.txt"), t);
        f.scan();
        QCOMPARE(f.store->exactDuplicates().size(), 0);
    }

    void notReadAgainForever()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.mobi"), QByteArray(60, '\0') + "BOOKMOBI" + QByteArray(200, '\0'));
        f.scan();
        f.write(QStringLiteral("a/uno.mobi"), QByteArray("PK\x03\x04", 4) + QByteArray(26, '\0') + "mimetypeapplication/epub+zip" + QByteArray(400, 'x'));
        f.scan();
        QCOMPARE(f.scan().updated, 0);
    }

    void issuesGoWithTheirFiles()
    {
        Fixture f;
        f.write(QStringLiteral("a/bueno.epub"), epub(QStringLiteral("Bueno")));
        f.write(QStringLiteral("a/roto.epub"), "PK\x03\x04roto");
        f.scan();
        QCOMPARE(f.store->issues().size(), 1);
        f.rename(QStringLiteral("a/roto.epub"), QStringLiteral("fuera.epub"));
        f.scan();
        QCOMPARE(f.store->issues().size(), 0);
        QCOMPARE(f.store->facets().issues, 0);
        // Al volver sigue estando estropeado.
        f.rename(QStringLiteral("fuera.epub"), QStringLiteral("a/roto.epub"));
        f.scan();
        QCOMPARE(f.store->issues().size(), 1);
        QCOMPARE(f.stateOf(QStringLiteral("roto")), QStringLiteral("ilegible"));
    }

    // Una descarga que acaba, y cambia de nombre, durante el escaneo.
    void renamedWhileScanning()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        bool on = true;
        f.readers.addSource(std::make_unique<OpenHook>([&] {
            if (on)
                f.rename(QStringLiteral("a/uno.epub"), QStringLiteral("a/final.epub"));
        }));
        f.scan();
        on = false;
        f.scan();
        QCOMPARE(f.store->issues().size(), 0);
        QCOMPARE(f.works(), 2);
        QCOMPARE(f.titleAt(QStringLiteral("final.epub")), QStringLiteral("Uno"));
    }

    void noPermissionIsSaid()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        LOCK(lock, f.path(QStringLiteral("a/uno.epub")));
        f.scan();
        QCOMPARE(f.store->issues().size(), 1);
        QCOMPARE(f.store->issues().first().type, IssueType::NoPermission);
    }

    // Renombrar el fichero para arreglar el título que salió de su nombre.
    void renamingFixesADeducedTitle()
    {
        Fixture f;
        f.write(QStringLiteral("a/Nadal, Eva - niebl.txt"), "hola");
        f.write(QStringLiteral("a/Nadal, Eva - corregido.txt"), "adiós");
        f.scan();
        f.correct(QStringLiteral("corregido"), QStringLiteral("Puesto a mano"));
        f.rename(QStringLiteral("a/Nadal, Eva - niebl.txt"), QStringLiteral("a/Ferrán, Julio - El faro.txt"));
        f.rename(QStringLiteral("a/Nadal, Eva - corregido.txt"), QStringLiteral("a/Nadal, Eva - Otro título.txt"));
        QCOMPARE(f.scan().moved, 2);
        QCOMPARE(f.titleAt(QStringLiteral("Ferrán, Julio - El faro.txt")), QStringLiteral("El faro"));
        QCOMPARE(f.titleAt(QStringLiteral("Nadal, Eva - Otro título.txt")), QStringLiteral("Puesto a mano"));
    }

    // Un rar en volúmenes es un solo libro, el primer volumen que haya: si llega el 1, sigue siéndolo.
    void theFirstVolumeArrivesLater()
    {
        Fixture f;
        const QByteArray rar = QByteArray("Rar!\x1A\x07\x00", 7) + QByteArray("aaaa");
        f.write(QStringLiteral("a/Faro.part2.rar"), rar + "dos");
        f.write(QStringLiteral("a/Faro.part3.rar"), rar + "tres3");
        f.scan();
        QCOMPARE(f.works(), 1);
        const qint64 work = f.scalar(QStringLiteral("SELECT id FROM obra")).toLongLong();
        f.scalar(QStringLiteral("UPDATE obra SET titulo = 'Corregido' WHERE id = ?"), { work });
        f.scalar(QStringLiteral("INSERT INTO correccion (obra, campo) VALUES (?, 'titulo')"), { work });
        f.write(QStringLiteral("a/Faro.part1.rar"), rar + "uno uno");
        f.scan();
        QCOMPARE(f.works(), 1);
        QCOMPARE(f.titleAt(QStringLiteral("Faro.part1.rar")), QStringLiteral("Corregido"));
    }

#ifdef Q_OS_LINUX
    // Nombres que empiezan por un carácter que la base de datos guarda de otra forma.
    void strangeFirstCharacter()
    {
        Fixture f;
        f.write(QStringLiteral("a/\uFFFEuno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/dos.epub"), epub(QStringLiteral("Dos")));
        f.scan();
        const ScanSummary s = f.scan();
        QCOMPARE(s.moved + s.added + s.updated, 0);
    }
#endif

    // Mover o borrar miles de libros a la vez no deja el catálogo bloqueado.
    void manyMovedAndMissing()
    {
        // Con cuatro veces más ficheros, cuatro veces más: si fuera cuadrático, serían dieciséis.
        const auto run = [](int files) -> qint64 {
            Fixture f;
            for (int i = 0; i < files; ++i) {
                f.write(QStringLiteral("a/m/%1.txt").arg(i), QByteArray("movido ") + QByteArray::number(i));
                f.write(QStringLiteral("a/b/%1.txt").arg(i), QByteArray("borrado ") + QByteArray::number(i));
                f.write(QStringLiteral("a/i/%1.txt").arg(i), "idéntico");
            }
            f.scan();
            f.rename(QStringLiteral("a/m"), QStringLiteral("a/movidos"));
            f.rename(QStringLiteral("a/i"), QStringLiteral("a/idénticos"));
            QDir(f.path(QStringLiteral("a/b"))).removeRecursively();
            QElapsedTimer timer;
            timer.start();
            const ScanSummary s = f.scan();
            return s.moved == 2 * files && s.missing == files ? timer.elapsed() : -1;
        };
        // El ordenador puede estar ocupado con otra cosa justo entonces: lo que cuenta es lo mejor de varias veces.
        qint64 small = 0;
        qint64 large = 0;
        for (int attempt = 0; attempt < 4; ++attempt) {
            small = run(750);
            large = run(3000);
            QVERIFY(small >= 0 && large >= 0);
            if (large < 6 * small + 500)
                return;
        }
        QFAIL(qPrintable(QStringLiteral("%1 y %2 ms").arg(small).arg(large)));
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
        QVERIFY2(timer.elapsed() < allowed(20000), qPrintable(QStringLiteral("%1 ms").arg(timer.elapsed())));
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

    // Más adentro de lo que se mira no se sabe qué hay: no es lo mismo que no haber nada.
    void tooDeepIsNotEmpty()
    {
#ifdef Q_OS_WIN
        QSKIP("La ruta no cabe en Windows.");
#endif
        Fixture f;
        const QString deep = QStringLiteral("a") + QStringLiteral("/x").repeated(101);
        f.write(deep + QStringLiteral("/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/y/dos.epub"), epub(QStringLiteral("Dos")));
        const WalkResult walk = walkCollection(f.path(QStringLiteral("a")), [](const QString &) { return FileKind::Book; });
        QCOMPARE(walk.files.size(), 1);
        QCOMPARE(walk.unreadableDirs, QStringList { deep.mid(2) });
    }

#ifdef Q_OS_WIN
    // Las carpetas acabadas en punto, que Windows no sabe abrir por su nombre: sus libros no han desaparecido.
    void foldersEndingInADot()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        const QString folder = QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(f.path(QStringLiteral("a/Nadal, E.")));
        QVERIFY(CreateDirectoryW(reinterpret_cast<const wchar_t *>(folder.utf16()), nullptr));
        const HANDLE file = CreateFileW(reinterpret_cast<const wchar_t *>((folder + QStringLiteral("\\El faro.epub")).utf16()),
            GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(file != INVALID_HANDLE_VALUE);
        CloseHandle(file);
        const WalkResult walk = walkCollection(f.path(QStringLiteral("a")), [](const QString &) { return FileKind::Book; });
        DeleteFileW(reinterpret_cast<const wchar_t *>((folder + QStringLiteral("\\El faro.epub")).utf16()));
        RemoveDirectoryW(reinterpret_cast<const wchar_t *>(folder.utf16()));
        const bool seen = walk.files.size() == 2;
        const bool said = !walk.unreadableFiles.isEmpty() || !walk.unreadableDirs.isEmpty();
        QVERIFY(seen || said);
    }

    // Una unidad entera, como un USB: su raíz ya termina en barra.
    void aWholeDriveIsWalked()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), epub(QStringLiteral("Uno")));
        f.write(QStringLiteral("a/x/dos.epub"), epub(QStringLiteral("Dos")));
        QString drive;
        for (char letter = 'Z'; letter > 'D' && drive.isEmpty(); --letter) {
            if (!QDir(QStringLiteral("%1:/").arg(QLatin1Char(letter))).exists())
                drive = QStringLiteral("%1:").arg(QLatin1Char(letter));
        }
        QVERIFY(!drive.isEmpty());
        QCOMPARE(QProcess::execute(QStringLiteral("subst.exe"), { drive, QDir::toNativeSeparators(f.path(QStringLiteral("a"))) }), 0);
        const auto undo = qScopeGuard([&] { QProcess::execute(QStringLiteral("subst.exe"), { drive, QStringLiteral("/D") }); });
        const WalkResult walk = walkCollection(drive + QLatin1Char('/'), [](const QString &) { return FileKind::Book; });
        QVERIFY(walk.rootAccessible);
        QStringList found;
        for (const WalkEntry &entry : walk.files)
            found << entry.path;
        found.sort();
        QCOMPARE(found, QStringList({ QStringLiteral("uno.epub"), QStringLiteral("x/dos.epub") }));
        QVERIFY(walk.unreadableDirs.isEmpty());
    }

    // Los enlaces a carpetas de Windows, que con MinGW parecen carpetas corrientes.
    void folderLinksAreNotFollowed()
    {
        Fixture f;
        f.write(QStringLiteral("a/x/uno.epub"), epub(QStringLiteral("Uno")));
        QProcess process;
        process.start(QStringLiteral("cmd.exe"), { QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
            QDir::toNativeSeparators(f.path(QStringLiteral("a/x/bucle"))), QDir::toNativeSeparators(f.path(QStringLiteral("a"))) });
        if (!process.waitForFinished() || process.exitCode() != 0 || !QFileInfo::exists(f.path(QStringLiteral("a/x/bucle/x/uno.epub"))))
            QSKIP("Aquí no se pueden hacer enlaces a carpetas.");
        QCOMPARE(f.scan().seen, 1);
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
