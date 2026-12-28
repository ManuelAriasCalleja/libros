// Convertir a EPUB, con un Calibre de mentira (`fake_convert`): lo que hace depende de lo que lea.

#include "../../core/tests/TimeLimit.hpp"
#include "EpubBuilder.hpp"
#include "SignalRecorder.hpp"
#include "libros/Convert.hpp"
#include "libros/Errors.hpp"
#include "libros/Library.hpp"
#include "libros/Scanner.hpp"
#include "libros/formats/Formats.hpp"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QLockFile>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <atomic>

using namespace libros;
using namespace libros::test;

using Stop = ConversionSummary::Stop;
using Reason = UnconvertedBook::Reason;

namespace {

struct Fixture {
    QTemporaryDir dir;
    ReaderRegistry readers;
    std::unique_ptr<Store> store;
    Collection collection;
    std::optional<Converter> converter = Converter { QStringLiteral(FAKE_CONVERT), {} };

    Fixture()
    {
        formats::registerAllFormats(readers);
        QDir(dir.path()).mkpath(QStringLiteral("a"));
        store = Store::open(path(QStringLiteral("datos/c.sqlite")));
        collection = store->addCollection(QStringLiteral("Mis libros"), path(QStringLiteral("a")));
        qputenv("FAKE_CONVERT_LOG", QFile::encodeName(path(QStringLiteral("llamadas"))));
    }
    ~Fixture() { qunsetenv("FAKE_CONVERT_LOG"); }

    QString path(const QString &relative) const { return dir.filePath(relative); }
    QString out() const { return path(QStringLiteral("Libros convertidos")); }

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

    ConversionSummary convert(const QList<qint64> &ids, const QString &folder = {},
        const std::atomic<bool> *cancel = nullptr, const std::function<void(const ConversionProgress &)> &progress = {})
    {
        return convertToEpub(
            *store, readers, [this] { return converter; }, folder.isEmpty() ? out() : folder, ids, cancel, progress);
    }

    // Todo lo que hay en la carpeta, también lo oculto y lo que se quedara a medias.
    QStringList made() const
    {
        QStringList names;
        QDirIterator it(out(), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            names << QDir(out()).relativeFilePath(it.filePath());
        }
        names.sort();
        return names;
    }

    // Lo que se le ha pedido al conversor, una lista por libro.
    QList<QStringList> calls() const
    {
        QList<QStringList> list;
        const QStringList lines
            = QString::fromUtf8(read(QStringLiteral("llamadas"))).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString &line : lines)
            list << line.split(QLatin1Char('\t'));
        return list;
    }

    // Los datos que lleva dentro el epub.
    BookMetadata metadata(const QString &name) const
    {
        QFile f(QDir(out()).filePath(name));
        return f.open(QIODevice::ReadOnly) ? readers.byFormat(QStringLiteral("epub"))->read(f).metadata
                                           : BookMetadata();
    }

    // El contenido y la fecha de todo lo que hay en la colección, carpetas incluidas.
    QMap<QString, QPair<qint64, QByteArray>> snapshot() const
    {
        QMap<QString, QPair<qint64, QByteArray>> all;
        QDirIterator it(path(QStringLiteral("a")), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
            QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            QFile f(it.filePath());
            const QByteArray data = it.fileInfo().isFile() && f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
            all.insert(it.filePath(), { it.fileInfo().lastModified().toMSecsSinceEpoch(), data });
        }
        return all;
    }
};

const QString convertedName = QStringLiteral("Libros convertidos");
const QString faro = QStringLiteral("El faro");
const QString goleta = QStringLiteral("La goleta");
const QString faroTxt = QStringLiteral("a/Ferrán, Julio - El faro.txt");
const QString goletaTxt = QStringLiteral("a/Nadal, Eva - La goleta.txt");

// Lo justo para que se vea que está protegido.
QByteArray protectedMobi()
{
    QByteArray header(248, '\0');
    qToBigEndian<quint16>(2, header.data() + 12);
    header.replace(16, 4, "MOBI");
    qToBigEndian<quint32>(232, header.data() + 20);
    qToBigEndian<quint32>(65001, header.data() + 28);
    QByteArray file(60, '\0');
    file += "BOOKMOBI" + QByteArray(8, '\0') + QByteArray(2 + 8, '\0');
    qToBigEndian<quint16>(1, file.data() + 76);
    qToBigEndian<quint32>(quint32(file.size()), file.data() + 78);
    return file + header;
}

} // namespace

class TestConvert : public QObject {
    Q_OBJECT

private slots:
    void convertsWithoutTouchingTheCollection()
    {
        Fixture f;
        f.write(faroTxt, "La niebla bajó al puerto.");
        f.write(goletaTxt, "CHARLA");
        f.scan();
        const auto before = f.snapshot();
        QList<ConversionProgress> steps;
        const ConversionSummary summary = f.convert(
            { f.work(faro), f.work(goleta) }, {}, nullptr, [&](const ConversionProgress &p) { steps << p; });
        QCOMPARE(summary.stop, Stop::None);
        QCOMPARE(summary.converted, 2);
        QCOMPARE(summary.skipped.size(), 0);
        QCOMPARE(f.made(), (QStringList { "El faro - Julio Ferrán.epub", "La goleta - Eva Nadal.epub" }));
        QCOMPARE(QFileInfo(summary.file).fileName(), QStringLiteral("El faro - Julio Ferrán.epub"));
        const BookMetadata data = f.metadata(QStringLiteral("El faro - Julio Ferrán.epub"));
        QCOMPARE(data.title, faro);
        QCOMPARE(data.contributors.size(), 1);
        QCOMPARE(data.contributors.first().name, QStringLiteral("Julio Ferrán"));
        QCOMPARE(f.snapshot(), before); // I-6, E-11
        // Al conversor no se le da nunca el fichero de la colección, sino una copia.
        const QList<QStringList> calls = f.calls();
        QCOMPARE(calls.size(), 2);
        for (const QStringList &call : calls)
            QVERIFY2(!call.value(0).startsWith(f.path(QStringLiteral("a/"))), qPrintable(call.value(0)));
        QCOMPARE(steps.first().done, 0);
        QCOMPARE(steps.last().done, 2);
        int highest = 0;
        for (const ConversionProgress &p : std::as_const(steps)) {
            QCOMPARE(p.total, 2);
            highest = std::max(highest, p.percent);
        }
        QCOMPARE(highest, 67); // y no el 99 que hay en medio de una línea
    }

    void convertingAgainConvertsNothing()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        QCOMPARE(f.convert({ f.work(faro) }).converted, 1);
        const ConversionSummary again = f.convert({ f.work(faro) });
        QCOMPARE(again.converted, 0);
        QCOMPARE(again.already, 1);
        QCOMPARE(QFileInfo(again.file).fileName(), QStringLiteral("El faro - Julio Ferrán.epub"));
        QCOMPARE(f.made().size(), 1);
        QCOMPARE(f.calls().size(), 1);
    }

    // Dos libros con el mismo título y el mismo autor no se pisan, y al repetir no se vuelven a hacer.
    void sameNameTwice()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(QStringLiteral("a/Sur/Ferrán, Julio - El faro.txt"), "otra edición");
        f.scan();
        QList<qint64> ids;
        for (int i = 0; i < 2; ++i)
            ids << f.store->scalar(QStringLiteral("SELECT id FROM obra ORDER BY id LIMIT 1 OFFSET ?"), { i })
                       .toLongLong();
        QCOMPARE(f.convert(ids).converted, 2);
        QCOMPARE(f.made(), (QStringList { "El faro - Julio Ferrán (2).epub", "El faro - Julio Ferrán.epub" }));
        QCOMPARE(f.convert(ids).already, 2);
    }

    void onlyWhatNeedsIt()
    {
        Fixture f;
        f.write(QStringLiteral("a/uno.epub"), simpleEpub(faro, QStringLiteral("Julio Ferrán")));
        f.write(QStringLiteral("a/El faro viejo.txt"), "uno");
        f.write(goletaTxt, "dos");
        f.write(QStringLiteral("a/Nadal, Eva - La goleta vieja.pdf"), "%PDF-1.4");
        f.write(
            QStringLiteral("a/Nadal, Eva - Albatros.doc"), "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1" + QByteArray(600, '\0'));
        f.scan();
        const qint64 withEpub = f.work(faro);
        const qint64 twice = f.work(goleta);
        const qint64 document = f.work(QStringLiteral("Albatros"));
        QVERIFY(withEpub && twice && document);
        QCOMPARE(f.store->groupWorks({ { withEpub, f.work(QStringLiteral("El faro viejo")) },
                     { twice, f.work(QStringLiteral("La goleta vieja")) } }),
            2);

        const ConversionSummary summary = f.convert({ withEpub, twice, document });
        QCOMPARE(summary.alreadyEpub, 1);
        QCOMPARE(summary.converted, 1);
        QCOMPARE(f.made(), QStringList { "La goleta - Eva Nadal.epub" });
        // Del que está en dos formatos, el que mejor se convierte.
        QCOMPARE(f.calls().size(), 1);
        QVERIFY(f.calls().first().value(0).endsWith(QStringLiteral(".txt")));
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().title, QStringLiteral("Albatros"));
        QCOMPARE(summary.skipped.first().reason, Reason::Format);
        QCOMPARE(summary.skipped.first().formats, QStringList { "doc" });
    }

    void failuresAreReported_data()
    {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<int>("reason");
        QTest::newRow("falla") << QByteArray("FALLA") << int(Reason::Failed);
        QTest::newRow("dice que sí y no hay nada") << QByteArray("MENTIRA") << int(Reason::Failed);
        QTest::newRow("no es un epub") << QByteArray("BASURA") << int(Reason::Failed);
        QTest::newRow("protegido") << QByteArray("PROTEGIDO") << int(Reason::Protected);
    }

    // El que falla se dice y no impide los demás; y no deja nada.
    void failuresAreReported()
    {
        QFETCH(QByteArray, content);
        QFETCH(int, reason);
        Fixture f;
        f.write(faroTxt, content);
        f.write(goletaTxt, "bien");
        f.scan();
        const ConversionSummary summary = f.convert({ f.work(faro), f.work(goleta) });
        QCOMPARE(summary.stop, Stop::None);
        QCOMPARE(summary.converted, 1);
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().title, faro);
        QCOMPARE(int(summary.skipped.first().reason), reason);
        QCOMPARE(f.made(), QStringList { "La goleta - Eva Nadal.epub" });
    }

    // La protección no se intenta quitar: ni se le da a Calibre.
    void protectedBooksAreNotTried()
    {
        Fixture f;
        f.write(QStringLiteral("a/Ferrán, Julio - El faro.mobi"), protectedMobi());
        f.scan();
        const ConversionSummary summary = f.convert({ f.work(faro) });
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().reason, Reason::Protected);
        QCOMPARE(f.calls().size(), 0);
        QVERIFY(!QFileInfo::exists(f.out())); // la carpeta se había creado para nada
    }

    void missingFilesAreReported()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        QVERIFY(QFile::remove(f.path(faroTxt))); // sin volver a escanear
        const ConversionSummary summary = f.convert({ f.work(faro) });
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().reason, Reason::Unavailable);
        QVERIFY(!QFileInfo::exists(f.out()));
    }

    // Se le para aunque no conteste, y lo que ya estaba hecho se queda.
    void cancellingLeavesNothingHalfDone()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(goletaTxt, "LENTO");
        f.scan();
        std::atomic<bool> cancel { false };
        QElapsedTimer timer;
        timer.start();
        const ConversionSummary summary = f.convert({ f.work(faro), f.work(goleta) }, {}, &cancel,
            [&](const ConversionProgress &p) { cancel = p.done == 1 && p.percent > 0; });
        QCOMPARE(summary.stop, Stop::Cancelled);
        QCOMPARE(summary.converted, 1);
        QCOMPARE(f.made(), QStringList { "El faro - Julio Ferrán.epub" });
        QVERIFY2(timer.elapsed() < allowed(10'000), qPrintable(QString::number(timer.elapsed())));
    }

    // Lo que dicen los libros no son opciones ni órdenes.
    void titlesAreOnlyText()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        const qint64 id = f.work(faro);
        BookEdit edit;
        edit.title = QStringLiteral("--output-profile=x; \"rm\" $(ls) & 100% `eco`");
        edit.authors = QStringList { QStringLiteral("Julio Ferrán"), QStringLiteral("Eva Nadal") };
        f.store->editBooks({ id }, edit);
        QCOMPARE(f.convert({ id }).converted, 1);
        const QStringList call = f.calls().first();
        QCOMPARE(call.size(), 5);
        QCOMPARE(call[2], QStringLiteral("--title=") + *edit.title);
        QCOMPARE(call[3], QStringLiteral("--authors=Julio Ferrán & Eva Nadal"));
        QCOMPARE(call[4], QStringLiteral("--author-sort=Ferrán, Julio & Nadal, Eva"));
        QCOMPARE(f.made().size(), 1);
        QCOMPARE(f.metadata(f.made().first()).title, *edit.title);
    }

    void neverInsideACollection()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(QStringLiteral("a/Sur/otro.txt"), "dos");
        f.scan();
        const auto before = f.snapshot();
        QStringList folders { f.path(QStringLiteral("a")), f.path(QStringLiteral("a/Sur")),
            f.path(QStringLiteral("a/nueva")), f.path(QStringLiteral("b/../a/Sur")) };
#ifdef Q_OS_UNIX
        QVERIFY(QFile::link(f.path(QStringLiteral("a/Sur")), f.path(QStringLiteral("enlace"))));
        folders << f.path(QStringLiteral("enlace")) << f.path(QStringLiteral("enlace/nueva"));
#endif
        for (const QString &folder : std::as_const(folders)) {
            const ConversionSummary summary = f.convert({ f.work(faro) }, folder);
            QVERIFY2(summary.stop == Stop::InsideCollection, qPrintable(folder));
            QCOMPARE(summary.collection, QStringLiteral("Mis libros"));
            const ConversionPlace place = conversionPlace(*f.store, { folder }, convertedName);
            QCOMPARE(place.folder, QString());
            QCOMPARE(place.collection, QStringLiteral("Mis libros"));
        }
        QCOMPARE(f.snapshot(), before);
        QCOMPARE(f.calls().size(), 0);
        // Se propone la primera que valga, aunque todavía no exista.
        folders << QString() << QStringLiteral("relativa") << f.path(QStringLiteral("no/está")) << f.dir.path();
        QCOMPARE(conversionPlace(*f.store, folders, convertedName).folder, f.out());
        QVERIFY(!QFileInfo::exists(f.out()));
    }

    // Siempre en una carpeta propia: lo que ya haya en la elegida no tiene que entrar en el catálogo.
    void theyHaveTheirOwnFolder()
    {
        Fixture f;
        QDir(f.dir.path()).mkpath(QStringLiteral("Documentos/Mis cosas/Otra"));
        const QString documents = f.path(QStringLiteral("Documentos"));
        const QString own = documents + QStringLiteral("/Libros convertidos");
        const auto place
            = [&](const QString &folder) { return conversionPlace(*f.store, { folder }, convertedName).folder; };
        QCOMPARE(place(documents), own);
        QCOMPARE(place(own), own); // y no una dentro de otra
        QVERIFY(QDir().mkpath(own + QStringLiteral("/dentro")));
        QCOMPARE(place(own), own);

        // Cuando ya es la de los convertidos, en ella, se la señale como se la señale y se llame como se llame.
        const Collection converted = f.store->convertedCollection(own);
        QVERIFY(converted.converted);
        QCOMPARE(place(documents), own);
        QCOMPARE(place(own + QStringLiteral("/dentro")), own);
        QCOMPARE(conversionPlace(*f.store, { own }, QStringLiteral("Converted books")).folder, own);

        // Una que tiene dentro una colección no puede ser otra.
        const QString mine = f.path(QStringLiteral("Documentos/Mis cosas"));
        QVERIFY(QDir().mkpath(mine + QStringLiteral("/Libros convertidos/Suya")));
        f.store->addCollection({}, mine + QStringLiteral("/Libros convertidos/Suya"));
        QCOMPARE(place(mine), QString());
        f.write(faroTxt, "uno");
        f.scan();
        QCOMPARE(f.convert({ f.work(faro) }, mine + QStringLiteral("/Libros convertidos")).stop, Stop::NotWritable);
    }

    // La excepción a E-11 es solo de esa: una colección cualquiera no lo es por llamarse así.
    void onlyTheConvertedCollectionTakesFiles()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(goletaTxt, "dos");
        f.scan();
        QVERIFY(QDir().mkpath(f.out()));
        const Collection same = f.store->addCollection({}, f.out());
        QVERIFY(!same.converted);
        QCOMPARE(f.convert({ f.work(faro) }).stop, Stop::InsideCollection);
        QCOMPARE(f.made(), QStringList());
        QCOMPARE(conversionPlace(*f.store, { f.dir.path() }, convertedName).folder, QString());
        QVERIFY_THROWS_EXCEPTION(Error, f.store->convertedCollection(f.out()));

        f.store->removeCollection(same.id);
        const Collection converted = f.store->convertedCollection(f.out());
        QCOMPARE(f.store->convertedCollection(f.out()).id, converted.id); // no se repite
        QCOMPARE(f.store->collections().size(), 2);
        QVERIFY(!f.store->collection(f.collection.id)->converted);
        QCOMPARE(f.convert({ f.work(faro) }).converted, 1);
        QCOMPARE(f.convert({ f.work(goleta) }, f.path(QStringLiteral("a"))).stop, Stop::InsideCollection);
        QCOMPARE(f.made(), QStringList { "El faro - Julio Ferrán.epub" });
    }

    // Si se cambia de sitio la de los convertidos, lo sigue siendo; si se le pone otra carpeta, no: puede tener libros
    // del usuario.
    void movingTheConvertedCollection()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        QVERIFY(QDir().mkpath(f.out()));
        const qint64 id = f.store->convertedCollection(f.out()).id;
        const QString moved = f.path(QStringLiteral("Disco/Libros convertidos"));
        QVERIFY(QDir().mkpath(moved));
        f.store->setCollectionRoot(id, moved);
        QVERIFY(f.store->collection(id)->converted);
        QCOMPARE(f.convert({ f.work(faro) }, moved).converted, 1);

        const QString mine = f.path(QStringLiteral("Novelas"));
        QVERIFY(QDir().mkpath(mine));
        f.store->setCollectionRoot(id, mine);
        QVERIFY(!f.store->collection(id)->converted);
        QCOMPARE(f.convert({ f.work(faro) }, mine).stop, Stop::InsideCollection);
        QVERIFY(QDir(mine).isEmpty());
        // Una del usuario no pasa a serlo por moverla a una carpeta que se llame así.
        f.store->setCollectionRoot(id, f.out());
        QVERIFY(!f.store->collection(id)->converted);
    }

    void whereItCannotBeSaved()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(QStringLiteral("fichero"), "no soy una carpeta");
        f.scan();
        for (const QString &folder : { f.path(QStringLiteral("no/está")), f.path(QStringLiteral("fichero")),
                 f.path(QStringLiteral("fichero/dentro")), QStringLiteral("relativa") })
            QVERIFY2(f.convert({ f.work(faro) }, folder).stop == Stop::NotWritable, qPrintable(folder));
        QCOMPARE(f.read(QStringLiteral("fichero")), QByteArray("no soy una carpeta"));

        QVERIFY(QDir().mkpath(f.out()));
        const auto allowedBefore = QFile::permissions(f.out());
        QFile::setPermissions(f.out(), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        const auto restore = qScopeGuard([&] { QFile::setPermissions(f.out(), allowedBefore); });
        if (QFile probe(f.out() + QStringLiteral("/x")); probe.open(QIODevice::WriteOnly)) {
            probe.remove();
            QSKIP("aquí los permisos de la carpeta no impiden escribir");
        }
        QCOMPARE(f.convert({ f.work(faro) }).stop, Stop::NotWritable);
        QVERIFY(QFileInfo::exists(f.out())); // no la ha creado él
    }

    void withoutCalibre()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        f.converter.reset();
        QCOMPARE(f.convert({ f.work(faro) }).stop, Stop::NoConverter);
        // Está, pero no arranca.
        f.converter = Converter { f.path(faroTxt), {} };
        QCOMPARE(f.convert({ f.work(faro) }).stop, Stop::NoConverter);
        QVERIFY(!QFileInfo::exists(f.out()));
    }

    void findsCalibre()
    {
        Fixture f;
        const QString program = QStringLiteral(FAKE_CONVERT);
        f.write(QStringLiteral("nada/ebook-convert"), "sin permiso para ejecutarse");
        f.write(QStringLiteral("flatpak/exports/bin/com.calibre_ebook.calibre"), "x");
        const QString exported = f.path(QStringLiteral("flatpak/exports/bin/com.calibre_ebook.calibre"));
        const QString missing = f.path(QStringLiteral("no/está"));

        QVERIFY(!findConverter({}));
        QVERIFY(!findConverter({ { missing, f.path(QStringLiteral("nada")) }, { missing }, program }));
        QVERIFY(!findConverter({ {}, { exported }, {} })); // queda el rastro, pero no hay Flatpak
#ifdef Q_OS_UNIX
        QVERIFY(!findConverter({ { f.path(QStringLiteral("nada/ebook-convert")) }, {}, {} }));
#endif
        std::optional<Converter> found = findConverter({ { missing, program }, { exported }, program });
        QVERIFY(found);
        QCOMPARE(QFileInfo(found->program), QFileInfo(program));
        QCOMPARE(found->flatpakApp, QString());
        found = findConverter({ { missing }, { missing, exported }, program });
        QVERIFY(found);
        QCOMPARE(found->program, program);
        QCOMPARE(found->flatpakApp, QStringLiteral("com.calibre_ebook.calibre"));
        // Los de verdad se pueden preguntar aunque no haya ninguno.
        QVERIFY(!systemConverterPlaces().programs.isEmpty());
    }

    // Con Flatpak la orden es otra, y el entorno hay que pasárselo.
    void throughFlatpak()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        f.converter = Converter { QStringLiteral(FAKE_CONVERT), QStringLiteral("com.calibre_ebook.calibre") };
        qputenv("CALIBRE_TEMP_DIR", "/no/es/esta");
        const auto restore = qScopeGuard([] { qunsetenv("CALIBRE_TEMP_DIR"); });
        QCOMPARE(f.convert({ f.work(faro) }).converted, 1);
        QCOMPARE(f.made(), QStringList { "El faro - Julio Ferrán.epub" });
    }

    // Desde la biblioteca, que es como lo pide la ventana.
    // Mandan los datos del original, aunque el EPUB esté mejor descrito; y se deshace y se rehace igual.
    void copiesJoinTheirOriginals()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(goletaTxt, "dos");
        f.scan();
        const qint64 original = f.work(faro), other = f.work(goleta);
        const ConversionSummary summary = f.convert({ original, other });
        QCOMPARE(summary.copies.size(), 2);
        QCOMPARE(summary.copies.first().workId, original);
        QVERIFY(summary.copies.first().known);
        // Hasta que no se escanea no hay nada que juntar.
        QCOMPARE(f.store->joinableCopies(summary.copies).size(), 0);
        const Collection converted = f.store->convertedCollection(f.out());
        QCOMPARE(f.store->joinableCopies(summary.copies).size(), 0);
        Scanner(*f.store, f.readers).scan(converted.id);
        const QList<QList<qint64>> groups = f.store->joinableCopies(summary.copies);
        QCOMPARE(groups.size(), 2);
        QCOMPARE(groups.first().first(), original);
        const auto together = [&](qint64 work) {
            QStringList formats;
            const QList<WorkFile> files = f.store->workFiles(work);
            for (const WorkFile &file : files)
                formats << file.format;
            return formats;
        };
        const QStringList alone { QStringLiteral("txt") }, both { QStringLiteral("txt"), QStringLiteral("epub") };
        // Sin pedirlo, ganaría el EPUB, que dice de quién es.
        QCOMPARE(f.store->groupWorks({ groups.first() }), 1);
        QCOMPARE(together(original), QStringList());
        QVERIFY(f.store->undo());
        QCOMPARE(f.store->groupWorks(groups, true), 2);
        QCOMPARE(together(original), both);
        QCOMPARE(together(other), both);
        QCOMPARE(f.store->duplicateGroups().size(), 0);
        QVERIFY(f.store->undo());
        QCOMPARE(together(original), alone);
        QVERIFY(f.store->redo());
        QCOMPARE(together(original), both);
        QCOMPARE(together(other), both);
        // Ya están en EPUB: ni se convierten otra vez ni se ofrece juntarlos.
        const ConversionSummary again = f.convert({ original, other });
        QCOMPARE(again.alreadyEpub, 2);
        QCOMPARE(again.copies.size(), 0);
        QCOMPARE(f.store->groupWorks(f.store->joinableCopies(summary.copies), true), 0);
    }

    // Lo que haya corregido el usuario en la copia no se pierde de vista.
    void correctedCopyWins()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        const qint64 original = f.work(faro);
        const ConversionSummary summary = f.convert({ original });
        Scanner(*f.store, f.readers).scan(f.store->convertedCollection(f.out()).id);
        const qint64 copy = f.store->joinableCopies(summary.copies).value(0).value(1);
        BookEdit edit;
        edit.series = QStringLiteral("Costas");
        QCOMPARE(f.store->editBooks({ copy }, edit), 1);
        QCOMPARE(f.store->groupWorks({ { original, copy } }, true), 1);
        QCOMPARE(f.store->book(copy)->series, QStringLiteral("Costas"));
        QCOMPARE(f.store->workFiles(copy).size(), 2);
    }

    // Juntar una copia nunca junta dos originales, ni lo que el usuario ha dicho que es distinto.
    void copiesThatAreNotJoined()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(QStringLiteral("a/Otra/Ferrán, Julio - El faro.txt"), "otra edición");
        f.write(QStringLiteral("a/Sin autor.txt"), "tres");
        f.scan();
        const QList<qint64> works = f.store->duplicateGroups().value(0).workIds;
        QCOMPARE(works.size(), 2);
        const ConversionSummary first = f.convert({ works[0] });
        const qint64 converted = f.store->convertedCollection(f.out()).id;
        Scanner(*f.store, f.readers).scan(converted);
        // Ni aunque se dijera que es suyo, si es ya parte del primero: se juntarían los dos originales.
        const QList<ConvertedCopy> wrong { { works[1], first.file, true } };
        QCOMPARE(f.store->joinableCopies(wrong).size(), 1);
        QCOMPARE(f.store->groupWorks(f.store->joinableCopies(first.copies), true), 1);
        QCOMPARE(f.store->joinableCopies(wrong).size(), 0);
        // Tampoco si se piden los dos a la vez para la misma copia.
        QVERIFY(f.store->undo());
        QCOMPARE(f.store->joinableCopies(first.copies + wrong).size(), 1);
        // Ni si el usuario ha dicho que no son el mismo.
        const qint64 copy = f.store->joinableCopies(first.copies).value(0).value(1);
        QCOMPARE(f.store->rejectGroups({ { works[0], copy } }), 1);
        QCOMPARE(f.store->joinableCopies(first.copies).size(), 0);
        QCOMPARE(f.convert({ works[0] }).copies.size(), 0);

        // De uno que ya estaba y no se sabe de quién es, no basta el título.
        const qint64 anonymous = f.work(QStringLiteral("Sin autor"));
        QVERIFY(anonymous);
        const ConversionSummary recent = f.convert({ anonymous });
        QCOMPARE(recent.converted, 1);
        Scanner(*f.store, f.readers).scan(converted);
        QCOMPARE(f.store->joinableCopies(recent.copies).size(), 1);
        QCOMPARE(f.convert({ anonymous }).copies.size(), 1);
        QVERIFY(f.store->undo());
        QVERIFY(QFile::rename(recent.file, f.path(QStringLiteral("aparte.epub"))));
        QVERIFY(QFile::rename(
            f.path(QStringLiteral("aparte.epub")), f.path(QStringLiteral("Libros convertidos/De antes.epub"))));
    }

    // De quién es cada EPUB no se adivina por el nombre: dos ediciones, o dos títulos que solo cambian en las
    // mayúsculas.
    void eachBookHasItsOwnCopy_data()
    {
        QTest::addColumn<QString>("title");
        QTest::newRow("dos ediciones") << QStringLiteral("El faro");
        QTest::newRow("mayúsculas") << QStringLiteral("EL FARO");
    }

    void eachBookHasItsOwnCopy()
    {
        QFETCH(QString, title);
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(QStringLiteral("a/Otra/Ferrán, Julio - Otro.txt"), "otra cosa");
        f.scan();
        const qint64 first = f.work(faro), second = f.work(QStringLiteral("Otro"));
        BookEdit edit;
        edit.title = title;
        QCOMPARE(f.store->editBooks({ second }, edit), 1);
        const ConversionSummary one = f.convert({ first });
        QCOMPARE(one.converted, 1);
        const qint64 converted = f.store->convertedCollection(f.out()).id;
        const auto rescan = [&] { return Scanner(*f.store, f.readers).scan(converted); };
        QCOMPARE(rescan().added, 1);
        // Otro día, el otro.
        const ConversionSummary two = f.convert({ second });
        QCOMPARE(two.converted, 1);
        QCOMPARE(two.already, 0);
        QCOMPARE(f.made().size(), 2);
        const ScanSummary scanned = rescan();
        QCOMPARE(scanned.added, 1);
        // Y repetirlo, en cualquier orden, no hace nada.
        QCOMPARE(f.convert({ second, first }).already, 2);
        QCOMPARE(f.convert({ first }).already, 1);
        QCOMPARE(f.made().size(), 2);
        // Cada uno, con el suyo.
        const QList<QList<qint64>> groups = f.store->joinableCopies(f.convert({ first, second }).copies);
        QCOMPARE(groups.size(), 2);
        QCOMPARE(f.store->groupWorks(groups, true), 2);
        for (const auto &[work, epub] : { std::pair(first, one.file), std::pair(second, two.file) }) {
            const QList<WorkFile> files = f.store->workFiles(work);
            QCOMPARE(files.size(), 2);
            QCOMPARE(QFileInfo(files.last().path).fileName(), QFileInfo(epub).fileName());
        }
    }

    // Borrado el EPUB de uno, su nombre no pasa a otro: entraría en el catálogo como si fuera del primero.
    void theNameOfADeletedCopyIsNotReused()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(QStringLiteral("a/Otra/Ferrán, Julio - El faro.txt"), "otra edición");
        f.scan();
        const QList<qint64> works = f.store->duplicateGroups().value(0).workIds;
        QCOMPARE(works.size(), 2);
        const ConversionSummary one = f.convert({ works[0] });
        const qint64 converted = f.store->convertedCollection(f.out()).id;
        Scanner(*f.store, f.readers).scan(converted);
        QCOMPARE(f.store->groupWorks(f.store->joinableCopies(one.copies), true), 1);
        f.write(QStringLiteral("Libros convertidos/otro.txt"), "para que la carpeta no se quede vacía");
        QVERIFY(QFile::remove(one.file));
        Scanner(*f.store, f.readers).scan(converted);
        const ConversionSummary two = f.convert({ works[1] });
        QCOMPARE(two.converted, 1);
        Scanner(*f.store, f.readers).scan(converted);
        QCOMPARE(f.store->workFiles(works[0]).size(), 1);
        QCOMPARE(f.store->joinableCopies(two.copies).size(), 1);
        // El suyo, en cambio, vuelve a su sitio: ya están juntos, y no se ofrece juntarlos.
        const ConversionSummary again = f.convert({ works[0] });
        QCOMPARE(again.converted, 1);
        QCOMPARE(again.file, one.file);
        QCOMPARE(again.copies.size(), 0);
        Scanner(*f.store, f.readers).scan(converted);
        QCOMPARE(f.store->workFiles(works[0]).size(), 2);
    }

    // Que esté en EPUB no sirve de nada si ese EPUB no está a mano.
    void anEpubThatIsAway()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(QStringLiteral("b/El faro.epub"), simpleEpub(faro, QStringLiteral("Julio Ferrán"), "dos"));
        f.scan();
        const qint64 other = f.store->addCollection({}, f.path(QStringLiteral("b"))).id;
        Scanner(*f.store, f.readers).scan(other);
        const QList<DuplicateGroup> same = f.store->duplicateGroups();
        QCOMPARE(same.size(), 1);
        QCOMPARE(f.store->groupWorks({ same.first().workIds }), 1);
        const qint64 work = f.store->searchIds({}, SortOrder::Title).value(0);
        QCOMPARE(f.convert({ work }).alreadyEpub, 1);
        QVERIFY(QDir().rename(f.path(QStringLiteral("b")), f.path(QStringLiteral("desconectado"))));
        const ConversionSummary summary = f.convert({ work });
        QCOMPARE(summary.alreadyEpub, 0);
        QCOMPARE(summary.converted, 1);
    }

    // Con el disco sin montar queda la carpeta vacía en la que se monta: ahí no se guarda, que el escaneo daría por
    // borrados los de antes (E-9).
    void theDiskIsNotMounted()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(goletaTxt, "dos");
        f.scan();
        QVERIFY(QDir().mkpath(f.path(QStringLiteral("disco"))));
        const QString folder = f.path(QStringLiteral("disco/Libros convertidos"));
        QCOMPARE(f.convert({ f.work(faro) }, folder).converted, 1);
        const qint64 converted = f.store->convertedCollection(folder).id;
        Scanner(*f.store, f.readers).scan(converted);
        QVERIFY(QDir().rename(folder, f.path(QStringLiteral("en otra parte"))));
        const QStringList places { folder, f.dir.path() };
        QCOMPARE(conversionPlace(*f.store, places, convertedName).folder, f.out());
        QCOMPARE(f.convert({ f.work(goleta) }, folder).stop, Stop::NotWritable);
        QVERIFY(!QFileInfo::exists(folder));
        // Si la carpeta la ha borrado el usuario, lo demás sigue ahí: se vuelve a hacer.
        f.write(QStringLiteral("disco/notas.txt"), "algo");
        QCOMPARE(conversionPlace(*f.store, places, convertedName).folder, folder);
        QCOMPARE(f.convert({ f.work(goleta) }, folder).converted, 1);
    }

    // Lo que dejó un programa muerto de golpe se recoge; lo de uno que sigue vivo, y lo que no es suyo, no.
    void abandonedWorkIsCleared()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.scan();
        QVERIFY(QDir().mkpath(f.out()));
        f.write(QStringLiteral("Libros convertidos/.libros-abcdef/libro.txt"), "copia");
        f.write(QStringLiteral("Libros convertidos/.libros-vivo12/libro.txt"), "copia");
        QLockFile alive(f.path(QStringLiteral("Libros convertidos/.libros-vivo12/en-uso")));
        QVERIFY(alive.tryLock(0));
        // Un proceso que ya no existe, en este equipo: Windows le da otro nombre que `machineHostName`.
        qint64 process = 0;
        QString host, program;
        QVERIFY(alive.getLockInfo(&process, &host, &program));
        f.write(
            QStringLiteral("Libros convertidos/.libros-abcdef/en-uso"), "999999999\nlibros\n" + host.toUtf8() + "\n");
        f.write(QStringLiteral("Libros convertidos/.libros-ajena1/foto.jpg"), "no es del programa");
        f.write(QStringLiteral("Libros convertidos/.libros-apuntes/a.txt"), "ni esto");
        QCOMPARE(f.convert({ f.work(faro) }).converted, 1);
        const QDir out(f.out());
        QVERIFY(!out.exists(QStringLiteral(".libros-abcdef")));
        QVERIFY(out.exists(QStringLiteral(".libros-vivo12/libro.txt")));
        QVERIFY(out.exists(QStringLiteral(".libros-ajena1/foto.jpg")));
        QVERIFY(out.exists(QStringLiteral(".libros-apuntes/a.txt")));
        QCOMPARE(out.entryList({ QStringLiteral(".libros-*") }, QDir::Dirs | QDir::Hidden).size(), 3);
    }

    // De un fichero vacío no sale un libro.
    void emptyFilesAreNotConverted()
    {
        Fixture f;
        f.write(faroTxt, "");
        f.write(QStringLiteral("a/Nadal, Eva - La goleta.txt"), "dos");
        f.scan();
        const ConversionSummary summary = f.convert({ f.work(faro), f.work(goleta) });
        QCOMPARE(summary.converted, 1);
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().reason, Reason::Failed);
        QCOMPARE(f.calls().size(), 1);
    }

    // Si a Calibre le falta sitio, el libro no está estropeado.
    void theDiskFillsUp()
    {
        Fixture f;
        f.write(faroTxt, "SINSITIO");
        f.write(goletaTxt, "dos");
        f.scan();
        const ConversionSummary summary = f.convert({ f.work(faro), f.work(goleta) });
        QCOMPARE(summary.stop, Stop::NoSpace);
        QCOMPARE(summary.skipped.size(), 0);
        QCOMPARE(f.made(), QStringList());
    }

    // Un lector que falla de mala manera es un libro que no se convierte, y no una tanda perdida.
    void aReaderThatThrows()
    {
        struct Thrower : FormatReader {
            QString format() const override { return QStringLiteral("txt"); }
            QStringList extensions() const override { return { QStringLiteral("txt") }; }
            int version() const override { return 1; }
            bool extractsMetadata() const override { return true; }
            bool matchesSignature(const QByteArray &) const override { return true; }
            ReadResult read(QIODevice &device) const override
            {
                if (device.readAll().contains("dos"))
                    throw std::bad_alloc();
                return {};
            }
        };
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(goletaTxt, "dos");
        f.scan();
        ReaderRegistry odd;
        odd.add(std::make_unique<Thrower>());
        const ConversionSummary summary
            = convertToEpub(*f.store, odd, [&f] { return f.converter; }, f.out(), { f.work(goleta) });
        QCOMPARE(summary.stop, Stop::None);
        QCOMPARE(summary.skipped.size(), 1);
        QCOMPARE(summary.skipped.first().reason, Reason::ReadError);
    }

    // Calibre parte los nombres por «and» y «with», y sin el de ordenar pone «Desconocido».
    void authorsAreGivenAsTheyAre()
    {
        Fixture f;
        f.write(QStringLiteral("a/Prueba.txt"), "uno");
        f.scan();
        const qint64 work = f.work(QStringLiteral("Prueba"));
        BookEdit edit;
        edit.authors = QStringList { QStringLiteral("Grupo Mar and Sal"), QStringLiteral("Eva Nadal") };
        QCOMPARE(f.store->editBooks({ work }, edit), 1);
        QCOMPARE(f.convert({ work }).converted, 1);
        const QStringList call = f.calls().value(0);
        QVERIFY(call.contains(QStringLiteral("--authors=Grupo Mar and Sal & Eva Nadal")));
        const QStringList sorts = call.filter(QStringLiteral("--author-sort="));
        QCOMPARE(sorts.size(), 1);
        QVERIFY2(sorts.first().endsWith(QStringLiteral(" & Nadal, Eva")), qPrintable(sorts.first()));
        QVERIFY(f.read(QStringLiteral("ajustes de Calibre")).contains("authors_split_regex"));
    }

    void throughTheLibrary()
    {
        Fixture f;
        f.write(faroTxt, "uno");
        f.write(goletaTxt, "LENTO");
        f.scan();
        auto readers = std::make_shared<ReaderRegistry>();
        formats::registerAllFormats(*readers);
        auto library = std::make_unique<Library>(f.path(QStringLiteral("datos/c.sqlite")), readers);
        library->findConverter = [] { return std::optional<Converter>(); };
        const SignalRecorder ready(library.get(), &Library::converterReady);
        library->loadConverter({ f.path(QStringLiteral("a")), f.dir.path() }, convertedName);
        QVERIFY(ready.wait());
        QCOMPARE(std::get<0>(ready.first()), false);
        QCOMPARE(std::get<1>(ready.first()).folder, f.out());

        library->findConverter = [&f] { return f.converter; };
        const SignalRecorder done(library.get(), &Library::conversionDone);
        const SignalRecorder scanned(library.get(), &Library::scanDone);
        library->convertToEpub({ f.work(faro) }, f.out());
        QVERIFY(done.wait());
        QCOMPARE(std::get<0>(done.first()).converted, 1);
        QCOMPARE(std::get<0>(done.first()).collection, convertedName);
        // Entra solo en el catálogo, con los datos del otro; no se agrupan por su cuenta, se proponen (M-6).
        QVERIFY(scanned.wait());
        QCOMPARE(std::get<0>(scanned.first()), convertedName);
        QCOMPARE(std::get<1>(scanned.first()).added, 1);
        const QList<Collection> all = f.store->collections();
        QCOMPARE(all.size(), 2);
        const QList<DuplicateGroup> groups = f.store->duplicateGroups();
        QCOMPARE(groups.size(), 1);
        QCOMPARE(groups.first().workIds.size(), 2);
        QVERIFY(groups.first().safe);
        // No es una operación sobre los datos: no hay nada que deshacer.
        QVERIFY(!f.store->lastChange());
        // Juntarlos, sí.
        const SignalRecorder joined(library.get(), &Library::copiesJoined);
        library->joinCopies(std::get<0>(done.first()).copies);
        QVERIFY(joined.wait());
        QCOMPARE(std::get<0>(joined.first()), 1);
        QCOMPARE(std::get<1>(joined.first()), 1);
        QCOMPARE(f.store->duplicateGroups().size(), 0);
        QCOMPARE(f.store->lastChange()->type, ChangeType::Group);

        // Cerrar el programa no espera a que acabe.
        const SignalRecorder progress(library.get(), &Library::conversionProgress);
        library->convertToEpub({ f.work(goleta) }, f.out());
        QVERIFY(progress.wait());
        QElapsedTimer timer;
        timer.start();
        library.reset();
        QVERIFY2(timer.elapsed() < allowed(10'000), qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(f.made(), QStringList { "El faro - Julio Ferrán.epub" });
    }
};

QTEST_GUILESS_MAIN(TestConvert)
#include "tst_convert.moc"
