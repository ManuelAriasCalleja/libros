// Portadas en miniatura: de dónde salen, la caché y los ficheros estropeados.

#include "EpubBuilder.hpp"
#include "SignalRecorder.hpp"
#include "libros/covers/CoverLoader.hpp"
#include "libros/formats/Formats.hpp"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QTemporaryDir>
#include <QTest>

using namespace libros;
using namespace libros::covers;
using namespace libros::test;

namespace {

QByteArray picture(const QColor &color, const QSize &size = { 400, 600 }, const char *format = "PNG")
{
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format);
    return data;
}

bool isColor(const QImage &image, const QColor &color)
{
    if (image.isNull())
        return false;
    const QColor c = image.pixelColor(image.width() / 2, image.height() / 2);
    return std::abs(c.red() - color.red()) < 12 && std::abs(c.green() - color.green()) < 12
        && std::abs(c.blue() - color.blue()) < 12;
}

struct Fixture {
    QTemporaryDir dir;
    std::shared_ptr<ReaderRegistry> readers = std::make_shared<ReaderRegistry>();

    Fixture()
    {
        formats::registerAllFormats(*readers);
        QDir(dir.path()).mkpath(QStringLiteral("libros"));
    }

    QString cache() const { return dir.filePath(QStringLiteral("cache")); }

    FileLocation write(const QString &name, const QByteArray &data, const QString &format, quint64 key = 1) const
    {
        const QString path = dir.filePath(QStringLiteral("libros/") + name);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(data);
        FileLocation l;
        l.path = path;
        l.format = format;
        l.coverKey = key;
        return l;
    }

    FileLocation epub(const QString &name, const QByteArray &image, quint64 key = 1) const
    {
        EpubOptions o;
        o.metadata = "<dc:title>T</dc:title>";
        o.cover = image;
        FileLocation l = write(name, makeEpub(o), QStringLiteral("epub"), key);
        l.coverPath = QStringLiteral("OEBPS/img/portada.jpg");
        return l;
    }

    QStringList cached() const
    {
        QStringList out;
        QDirIterator it(cache(), QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext())
            out << it.next();
        return out;
    }
};

} // namespace

class TestCovers : public QObject {
    Q_OBJECT

private slots:
    void coverOfAnEpubIsShrunkAndKept()
    {
        Fixture f;
        const FileLocation book = f.epub(QStringLiteral("a.epub"), picture(Qt::red, { 800, 1200 }));
        CoverLoader loader(f.cache(), f.readers);
        const QImage image = loader.load(book);
        QCOMPARE(image.size(), CoverLoader::thumbnailSize);
        QVERIFY(isColor(image, Qt::red));
        QCOMPARE(f.cached().size(), 1);
        // La segunda vez sale de la caché, aunque el libro ya no esté.
        QVERIFY(QFile::remove(book.path));
        QVERIFY(isColor(loader.load(book), Qt::red));
        // Con otra huella es otro libro.
        FileLocation other = book;
        other.coverKey = 2;
        QVERIFY(loader.load(other).isNull());
    }

    // Las miniaturas de la versión 0.3 eran más pequeñas: se vuelven a sacar del libro, si está, y sobran las de antes.
    void olderThumbnailsAreReplaced()
    {
        Fixture f;
        const auto older = [&](quint64 key, const QByteArray &data) {
            const QString path = QStringLiteral("%1/00/%2.jpg").arg(f.cache()).arg(key, 16, 16, QLatin1Char('0'));
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() ? path : QString();
        };
        CoverLoader loader(f.cache(), f.readers);
        const FileLocation book = f.epub(QStringLiteral("a.epub"), picture(Qt::red, { 800, 1200 }));
        const QString first = older(1, picture(Qt::blue, { 240, 360 }, "JPEG"));
        QVERIFY(!first.isEmpty());
        // Con el disco sin conectar, la que hay.
        FileLocation away = book;
        away.path += QStringLiteral(".no-está");
        QImage image = loader.load(away);
        QVERIFY(isColor(image, Qt::blue));
        QCOMPARE(f.cached(), QStringList { first });
        image = loader.load(book);
        QVERIFY(isColor(image, Qt::red));
        QCOMPARE(image.size(), CoverLoader::thumbnailSize);
        QCOMPARE(f.cached().size(), 1);
        QVERIFY(!QFile::exists(first));
        QCOMPARE(loader.load(away).size(), CoverLoader::thumbnailSize);

        // Las que no hubo que reducir, y las de los que no tenían portada, siguen valiendo: ni se abre el libro.
        const FileLocation small = f.epub(QStringLiteral("b.epub"), picture(Qt::red, { 800, 1200 }), 2);
        QVERIFY(!older(2, picture(Qt::blue, { 200, 300 }, "JPEG")).isEmpty());
        QVERIFY(isColor(loader.load(small), Qt::blue));
        const FileLocation none = f.epub(QStringLiteral("c.epub"), picture(Qt::red), 3);
        QVERIFY(!older(3, {}).isEmpty());
        QVERIFY(loader.load(none).isNull());
        // Y si está estropeada, como si no estuviera.
        const FileLocation damaged = f.epub(QStringLiteral("d.epub"), picture(Qt::red), 4);
        QVERIFY(!older(4, QByteArray(500, 'z')).isEmpty());
        QVERIFY(isColor(loader.load(damaged), Qt::red));
        QCOMPARE(f.cached().size(), 4);
        // Al hacer sitio también se van las de antes.
        CoverLoader::trim(f.cache(), 0);
        QCOMPARE(f.cached(), QStringList());
    }

    void nothingIsWrittenNextToTheBooks()
    {
        Fixture f;
        const FileLocation book = f.epub(QStringLiteral("a.epub"), picture(Qt::red));
        CoverLoader(f.cache(), f.readers).load(book);
        QCOMPARE(QDir(f.dir.filePath(QStringLiteral("libros"))).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden),
            QStringList { QStringLiteral("a.epub") });
    }

    void calibreCoverWhenTheBookHasNone()
    {
        Fixture f;
        FileLocation pdf = f.write(QStringLiteral("x/a.pdf"), "%PDF-1.4", QStringLiteral("pdf"));
        f.write(QStringLiteral("x/cover.jpg"), picture(Qt::blue, { 300, 450 }, "JPG"), {});
        CoverLoader loader(f.cache(), f.readers);
        // Sin nada de Calibre, un cover.jpg cualquiera no se toma por la portada.
        QVERIFY(loader.load(pdf).isNull());
        pdf.external = true;
        pdf.coverKey = 2;
        QVERIFY(isColor(loader.load(pdf), Qt::blue));
    }

    void firstPageOfAComic()
    {
        Fixture f;
        const QByteArray zip = ZipBuilder()
                                   .add(QStringLiteral("pag02.png"), picture(Qt::green))
                                   .add(QStringLiteral("pag01.png"), picture(Qt::blue))
                                   .add(QStringLiteral("leeme.txt"), "x")
                                   .build();
        CoverLoader loader(f.cache(), f.readers);
        QVERIFY(isColor(loader.load(f.write(QStringLiteral("a.cbz"), zip, QStringLiteral("cbz"), 1)), Qt::blue));
        QVERIFY(isColor(loader.load(f.write(QStringLiteral("a.cbr"), zip, QStringLiteral("cbr"), 2)), Qt::blue));
    }

    void badImages_data()
    {
        QTest::addColumn<QByteArray>("data");
        QTest::newRow("vacía") << QByteArray();
        QTest::newRow("basura") << QByteArray(3000, 'z');
        QTest::newRow("jpeg truncado") << QByteArray("\xFF\xD8\xFF\xE0 nada", 9);
        QTest::newRow("png sin datos") << QByteArray("\x89PNG\r\n\x1A\n", 8);
        QTest::newRow("diminuta") << picture(Qt::red, { 2, 2 });
        // Un PNG que dice medir 60000 × 60000.
        QByteArray bomb = picture(Qt::red, { 64, 64 });
        bomb.replace(16, 8, QByteArray("\x00\x00\xEA\x60\x00\x00\xEA\x60", 8));
        QTest::newRow("desmesurada") << bomb;
        QTest::newRow("svg") << QByteArray("<svg xmlns='http://www.w3.org/2000/svg' width='300' height='300'/>");
    }

    void badImages()
    {
        QFETCH(QByteArray, data);
        Fixture f;
        FileLocation book = f.epub(QStringLiteral("a.epub"), data.isEmpty() ? QByteArray(" ") : data);
        CoverLoader loader(f.cache(), f.readers);
        QVERIFY(loader.load(book).isNull());
        // Se apunta que no tiene, para no volver a mirarlo.
        QCOMPARE(f.cached().size(), 1);
        QCOMPARE(QFileInfo(f.cached().first()).size(), 0);
    }

    // Si el disco no está, no se apunta nada: al volver, la portada tiene que aparecer.
    void unavailableBookIsTriedAgain()
    {
        Fixture f;
        const FileLocation book = f.epub(QStringLiteral("a.epub"), picture(Qt::red));
        CoverLoader loader(f.cache(), f.readers);
        QVERIFY(QFile::rename(book.path, book.path + QStringLiteral(".x")));
        QVERIFY(loader.load(book).isNull());
        QCOMPARE(f.cached().size(), 0);
        QVERIFY(QFile::rename(book.path + QStringLiteral(".x"), book.path));
        QVERIFY(isColor(loader.load(book), Qt::red));
    }

    void transparencyBecomesWhite()
    {
        Fixture f;
        QImage image(200, 300, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        QByteArray data;
        QBuffer buffer(&data);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        const FileLocation book = f.epub(QStringLiteral("a.epub"), data);
        CoverLoader loader(f.cache(), f.readers);
        loader.load(book);
        QVERIFY(isColor(loader.load(book), Qt::white)); // la de la caché
    }

    void requestsAreAnsweredInThreads()
    {
        Fixture f;
        CoverLoader loader(f.cache(), f.readers);
        const SignalRecorder ready(&loader, &CoverLoader::ready);
        const SignalRecorder dropped(&loader, &CoverLoader::dropped);
        const FileLocation book = f.epub(QStringLiteral("a.epub"), picture(Qt::red));
        for (int i = 1; i <= 500; ++i)
            loader.request(i, book);
        // Cada petición se contesta o se olvida; ninguna se pierde.
        QTRY_COMPARE_WITH_TIMEOUT(ready.size() + dropped.size(), 500, 20000);
        QVERIFY(ready.size() >= 200);
    }

    void closingWithRequestsPending()
    {
        Fixture f;
        const FileLocation book = f.epub(QStringLiteral("a.epub"), picture(Qt::red, { 2000, 3000 }));
        CoverLoader loader(f.cache(), f.readers);
        for (int i = 1; i <= 200; ++i) {
            FileLocation l = book;
            l.coverKey = quint64(i);
            loader.request(i, l);
        }
    }

    // Con la caché puesta en una carpeta con fotos, las fotos no se tocan.
    void trimOnlyTouchesItsOwn()
    {
        Fixture f;
        const QStringList others { QStringLiteral("playa.jpg"), QStringLiteral("Vacaciones/playa.JPG"), QStringLiteral("ab/playa.jpg"),
            QStringLiteral("ab/cd/ab0123456789abcd.jpg"), QStringLiteral("cd/ab0123456789abcd.jpg"), QStringLiteral("ab/AB0123456789ABCD.jpg"),
            QStringLiteral("ab/abuela.jpg"), QStringLiteral("ab0/ab0123456789abcd.jpg"), QStringLiteral("ab/ab0123456789abcd-1.jpg"),
            QStringLiteral("cd/ab0123456789abcd-720.jpg") };
        for (const QString &name : others) {
            const QString path = f.cache() + QLatin1Char('/') + name;
            QDir().mkpath(QFileInfo(path).absolutePath());
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray(5000, 'x'));
        }
        CoverLoader::trim(f.cache(), 0);
        for (const QString &name : others)
            QVERIFY2(QFile::exists(f.cache() + QLatin1Char('/') + name), qPrintable(name));
    }

    // Que falle el disco a mitad no es que no tenga portada.
    void hugeAndHostileImages()
    {
        Fixture f;
        CoverLoader loader(f.cache(), f.readers);
        // Un JPEG con miles de barridos, y un PNG que dice medir más de lo razonable.
        QByteArray scans = picture(Qt::red, { 100, 150 }, "JPEG");
        const qsizetype sos = scans.lastIndexOf("\xFF\xDA");
        scans.insert(sos, scans.mid(sos, 10).repeated(5000));
        QVERIFY(loader.load(f.epub(QStringLiteral("1.epub"), scans, 1)).isNull());
        QByteArray png = picture(Qt::red, { 100, 150 });
        png.replace(16, 8, QByteArray("\x00\x00\x4E\x00\x00\x00\x4E\x00", 8));
        QVERIFY(loader.load(f.epub(QStringLiteral("2.epub"), png, 2)).isNull());
    }

    // La misma imagen recién sacada que de la caché.
    void sameFromTheCache()
    {
        Fixture f;
        QImage image(300, 450, QImage::Format_ARGB32);
        image.fill(QColor(255, 0, 0, 0));
        QByteArray data;
        QBuffer buffer(&data);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        CoverLoader loader(f.cache(), f.readers);
        const FileLocation file = f.epub(QStringLiteral("t.epub"), data);
        QVERIFY(isColor(loader.load(file), Qt::white));
        QVERIFY(isColor(loader.load(file), Qt::white));
    }

    // Las páginas de los cómics que macOS guarda al lado, o que están rotas, no son la portada.
    void secondPageIfTheFirstIsBad()
    {
        Fixture f;
        ZipBuilder zip;
        zip.add(QStringLiteral("._001.png"), "basura de macOS que no es una imagen");
        zip.add(QStringLiteral("001.png"), "x");
        zip.add(QStringLiteral("002.png"), picture(Qt::blue));
        CoverLoader loader(f.cache(), f.readers);
        QVERIFY(isColor(loader.load(f.write(QStringLiteral("c.cbz"), zip.build(), QStringLiteral("cbz"))), Qt::blue));
    }

#ifdef Q_OS_UNIX
    // Una tubería, o un dispositivo, en el sitio de la portada: ni se queda esperando ni llena la memoria.
    void aCoverThatIsNotAFile()
    {
        Fixture f;
        FileLocation book = f.write(QStringLiteral("x/a.txt"), "hola", QStringLiteral("txt"));
        book.external = true;
        QVERIFY(QFile::link(QStringLiteral("/dev/zero"), f.dir.filePath(QStringLiteral("libros/x/cover.jpg"))));
        CoverLoader loader(f.cache(), f.readers);
        QVERIFY(loader.load(book).isNull());
    }
#endif

    // La caché es un apaño: estropeada, sin permiso o sin sitio, las portadas salen igual.
    void damagedCache()
    {
        Fixture f;
        {
            CoverLoader loader(f.cache(), f.readers);
            QVERIFY(isColor(loader.load(f.epub(QStringLiteral("1.epub"), picture(Qt::red), 1)), Qt::red));
        }
        const QStringList cached = f.cached();
        QCOMPARE(cached.size(), 1);
        for (const QByteArray &garbage : { QByteArray(500, 'z'), QByteArray("\xFF\xD8\xFF\xE0 cortado") }) {
            QFile file(cached.first());
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(garbage);
            file.close();
            CoverLoader loader(f.cache(), f.readers);
            QVERIFY(isColor(loader.load(f.epub(QStringLiteral("1.epub"), picture(Qt::red), 1)), Qt::red));
        }
        // Un fichero donde tendría que ir la carpeta.
        QVERIFY(QDir(f.cache()).removeRecursively());
        QFile file(f.cache());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        CoverLoader loader(f.cache(), f.readers);
        QVERIFY(isColor(loader.load(f.epub(QStringLiteral("1.epub"), picture(Qt::red), 1)), Qt::red));
        CoverLoader::trim(f.cache(), 0);
        QVERIFY(QFile::exists(f.cache()));
    }

    void trimRemovesTheOldest()
    {
        Fixture f;
        CoverLoader loader(f.cache(), f.readers);
        for (int i = 1; i <= 4; ++i) {
            loader.load(f.epub(QStringLiteral("%1.epub").arg(i), picture(Qt::red), quint64(i)));
            QFile file(f.cached().isEmpty() ? QString() : QStringLiteral("%1/00/%2-720.jpg").arg(f.cache()).arg(i, 16, 16, QLatin1Char('0')));
            QVERIFY(file.exists());
            QVERIFY(file.open(QIODevice::ReadWrite));
            file.setFileTime(QDateTime::currentDateTime().addDays(i - 10), QFileDevice::FileModificationTime);
        }
        qint64 total = 0;
        const QStringList all = f.cached();
        for (const QString &p : all)
            total += QFileInfo(p).size();
        CoverLoader::trim(f.cache(), total / 2);
        const QStringList left = f.cached();
        QCOMPARE(left.size(), 2);
        for (const QString &p : left)
            QVERIFY(p.endsWith(QStringLiteral("3-720.jpg")) || p.endsWith(QStringLiteral("4-720.jpg")));
    }
};

QTEST_MAIN(TestCovers)
#include "tst_covers.moc"
