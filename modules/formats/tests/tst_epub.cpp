// El lector de epub, con ficheros buenos y estropeados.

#include "EpubBuilder.hpp"
#include "OpfParser.hpp"
#include "Readers.hpp"
#include "libros/formats/Formats.hpp"

#include <QBuffer>
#include <QTest>

using namespace libros;
using namespace libros::test;

namespace {

ReadResult readEpub(QByteArray data)
{
    QBuffer buffer(&data);
    buffer.open(QIODevice::ReadOnly);
    return formats::makeEpubReader()->read(buffer);
}

QStringList names(const BookMetadata &m)
{
    QStringList out;
    for (const Contributor &c : m.contributors)
        out << c.name;
    return out;
}

} // namespace

class TestEpub : public QObject {
    Q_OBJECT

private slots:
    void epub2()
    {
        EpubOptions o;
        o.metadata = "<dc:title>El faro y la niebla</dc:title>"
                     "<dc:creator opf:role=\"aut\" opf:file-as=\"Asimov, Isaac\">Isaac Asimov</dc:creator>"
                     "<dc:creator opf:role=\"trl\">Eva Nadal</dc:creator>"
                     "<dc:contributor opf:role=\"bkp\">calibre</dc:contributor>"
                     "<dc:language>es-ES</dc:language>"
                     "<dc:identifier opf:scheme=\"UUID\">f3a1c2d4-0000</dc:identifier>"
                     "<dc:identifier opf:scheme=\"ISBN\">978-0-306-40615-7</dc:identifier>"
                     "<dc:publisher>Inventada</dc:publisher>"
                     "<dc:date opf:event=\"modification\">2012-01-01</dc:date>"
                     "<dc:date opf:event=\"publication\">1952</dc:date>"
                     "<dc:description>&lt;p&gt;Segunda parte.&lt;/p&gt;</dc:description>"
                     "<dc:subject>Viajes, Novela</dc:subject><dc:subject>novela</dc:subject>"
                     "<meta name=\"calibre:series\" content=\"Faros\"/>"
                     "<meta name=\"calibre:series_index\" content=\"4.5\"/>"
                     "<meta name=\"cover\" content=\"img1\"/>";
        o.manifest = "<item id=\"img1\" href=\"img/portada.jpg\" media-type=\"image/jpeg\"/>";
        const ReadResult r = readEpub(makeEpub(o));
        QVERIFY(r.readable);
        QVERIFY(!r.issue.has_value());
        const BookMetadata &m = r.metadata;
        QCOMPARE(m.title, QStringLiteral("El faro y la niebla"));
        QCOMPARE(names(m), (QStringList { QStringLiteral("Isaac Asimov"), QStringLiteral("Eva Nadal") }));
        QCOMPARE(m.contributors[0].fileAs, QStringLiteral("Asimov, Isaac"));
        QCOMPARE(m.contributors[1].role, Role::Translator);
        QCOMPARE(m.language, QStringLiteral("es"));
        QCOMPARE(m.isbn, QStringLiteral("9780306406157"));
        QCOMPARE(m.publisher, QStringLiteral("Inventada"));
        QCOMPARE(m.date, QStringLiteral("1952"));
        QCOMPARE(m.description, QStringLiteral("Segunda parte."));
        QCOMPARE(m.tags, (QStringList { QStringLiteral("Viajes"), QStringLiteral("Novela") }));
        QCOMPARE(m.series, QStringLiteral("Faros"));
        QCOMPARE(m.seriesIndex, std::optional(4.5));
        QCOMPARE(m.coverPath, QStringLiteral("OEBPS/img/portada.jpg"));
    }

    void epub3()
    {
        EpubOptions o;
        o.version = QStringLiteral("3.0");
        o.metadata = "<dc:title id=\"t1\">Subtítulo</dc:title><dc:title id=\"t2\">Título</dc:title>"
                     "<meta refines=\"#t2\" property=\"title-type\">main</meta>"
                     "<dc:creator id=\"a\">Ana Pérez</dc:creator>"
                     "<meta refines=\"#a\" property=\"role\" scheme=\"marc:relators\">aut</meta>"
                     "<meta refines=\"#a\" property=\"file-as\">Pérez, Ana</meta>"
                     "<dc:creator id=\"i\">Juan Pi</dc:creator>"
                     "<meta refines=\"#i\" property=\"role\">ill</meta>"
                     "<meta property=\"belongs-to-collection\" id=\"c\">La saga</meta>"
                     "<meta refines=\"#c\" property=\"group-position\">2</meta>"
                     "<meta property=\"dcterms:modified\">2020-01-01T00:00:00Z</meta>";
        o.manifest = "<item id=\"x\" href=\"img/portada.jpg\" media-type=\"image/jpeg\" "
                     "properties=\"cover-image\"/>";
        const ReadResult r = readEpub(makeEpub(o));
        QCOMPARE(r.metadata.title, QStringLiteral("Título"));
        QCOMPARE(r.metadata.contributors.size(), 2);
        QCOMPARE(r.metadata.contributors[0].fileAs, QStringLiteral("Pérez, Ana"));
        QCOMPARE(r.metadata.contributors[1].role, Role::Illustrator);
        QCOMPARE(r.metadata.series, QStringLiteral("La saga"));
        QCOMPARE(r.metadata.seriesIndex, std::optional(2.0));
        QCOMPARE(r.metadata.coverPath, QStringLiteral("OEBPS/img/portada.jpg"));
    }

    void severalAuthorsInOneElement()
    {
        const ReadResult r = readEpub(simpleEpub(QStringLiteral("Dos"), QStringLiteral("Uno Primero & Dos Segundo")));
        QCOMPARE(names(r.metadata), (QStringList { QStringLiteral("Uno Primero"), QStringLiteral("Dos Segundo") }));
    }

    void withoutContainerAnyOpfWillDo()
    {
        EpubOptions o;
        o.container = false;
        o.metadata = "<dc:title>Sin container</dc:title>";
        QCOMPARE(readEpub(makeEpub(o)).metadata.title, QStringLiteral("Sin container"));
    }

    void undeclaredEntitiesAreTolerated()
    {
        EpubOptions o;
        o.metadata = "<dc:title>Espa&ntilde;a&nbsp;y &desconocida; m&aacute;s</dc:title>";
        const ReadResult r = readEpub(makeEpub(o));
        QVERIFY(r.readable);
        QCOMPARE(r.metadata.title, QStringLiteral("España y más"));
    }

    void brokenXmlKeepsWhatWasRead()
    {
        EpubOptions o;
        o.metadata = "<dc:title>A medias</dc:title><dc:creator>Ana</dc:creator><mal>";
        const ReadResult r = readEpub(makeEpub(o));
        QVERIFY(r.readable);
        QCOMPARE(r.issue, std::optional(IssueType::Corrupt));
        QCOMPARE(r.metadata.title, QStringLiteral("A medias"));
        QVERIFY(r.metadata.hasAuthor());
    }

    void drmIsReportedAndFontsAreNot()
    {
        const auto encryption = [](const char *algorithm) {
            return QByteArray("<encryption xmlns:enc=\"http://www.w3.org/2001/04/xmlenc#\"><enc:EncryptedData>"
                              "<enc:EncryptionMethod Algorithm=\"")
                + algorithm
                + "\"/><enc:CipherData><enc:CipherReference URI=\"OEBPS/x\"/></enc:CipherData>"
                  "</enc:EncryptedData></encryption>";
        };
        EpubOptions o;
        o.metadata = "<dc:title>Protegido</dc:title>";
        o.encryption = encryption("http://www.w3.org/2001/04/xmlenc#aes128-cbc");
        ReadResult r = readEpub(makeEpub(o));
        QVERIFY(r.readable);
        QCOMPARE(r.issue, std::optional(IssueType::Protected));
        QCOMPARE(r.metadata.title, QStringLiteral("Protegido"));

        o.encryption = encryption("http://www.idpf.org/2008/embedding");
        r = readEpub(makeEpub(o));
        QVERIFY(!r.issue.has_value());
    }

    void defectiveFiles_data()
    {
        QTest::addColumn<QByteArray>("data");
        const QByteArray good = simpleEpub(QStringLiteral("Bueno"), QStringLiteral("Ana"));
        QTest::newRow("basura") << QByteArray(5000, 'z');
        QTest::newRow("minúsculo") << QByteArray("PK");
        QTest::newRow("truncado") << good.left(good.size() / 2);
        QTest::newRow("sin el final") << good.left(good.size() - 10);
        QByteArray badOffset = good;
        badOffset.replace(badOffset.size() - 6, 4, QByteArray("\xF0\xFF\xFF\x7F", 4));
        QTest::newRow("índice fuera del fichero") << badOffset;
        QByteArray manyEntries = good;
        manyEntries.replace(manyEntries.size() - 12, 2, QByteArray("\xFE\xFF", 2));
        QTest::newRow("más entradas de las que hay") << manyEntries;
        QTest::newRow("sin OPF") << ZipBuilder().add(QStringLiteral("a.txt"), "hola").build();
        QByteArray damaged = good;
        const qsizetype at = damaged.indexOf("OEBPS/content.opf") + 40;
        for (qsizetype i = at; i < at + 20; ++i)
            damaged[i] = char(damaged[i] ^ 0x5A);
        QTest::newRow("contenido estropeado") << damaged;
        // Anuncia un OPF de 4 GB para agotar la memoria.
        QByteArray bomb = ZipBuilder().add(QStringLiteral("content.opf"), QByteArray(100, ' ')).build();
        const qsizetype dir = bomb.indexOf("PK\x01\x02");
        bomb.replace(dir + 24, 4, QByteArray("\xF0\xFF\xFF\xFF", 4));
        QTest::newRow("bomba") << bomb;
        // Dice medir 100 octetos, pero se descomprime en un millón.
        QByteArray lying = ZipBuilder().add(QStringLiteral("content.opf"), QByteArray(1'000'000, ' ')).build();
        const qsizetype lyingDir = lying.indexOf("PK\x01\x02");
        lying.replace(lyingDir + 24, 4, QByteArray("\x64\x00\x00\x00", 4));
        QTest::newRow("miente sobre su tamaño") << lying;
    }

    void defectiveFiles()
    {
        QFETCH(QByteArray, data);
        const ReadResult r = readEpub(data);
        QVERIFY(!r.readable);
        QCOMPARE(r.issue, std::optional(IssueType::Corrupt));
    }

    // Estropear al azar no debe colgar ni tirar el programa (con los detectores de memoria
    // activados, además, se ve cualquier acceso indebido).
    void randomDamageIsSurvived()
    {
        const QByteArray good = simpleEpub(QStringLiteral("Bueno"), QStringLiteral("Ana"), QByteArray(2000, 'q'));
        quint32 seed = 12345;
        for (int i = 0; i < 3000; ++i) {
            QByteArray bad = good;
            for (int j = 0; j < 8; ++j) {
                seed = seed * 1664525 + 1013904223;
                bad[qsizetype((seed >> 8) % quint32(bad.size()))] = char(seed >> 24);
            }
            readEpub(bad);
        }
    }

    void signaturesChooseTheReader()
    {
        ReaderRegistry registry;
        formats::registerAllFormats(registry);
        const auto formatOf = [&](const char *extension, const QByteArray &head) {
            const FormatReader *reader = registry.find(QString::fromLatin1(extension), head);
            return reader ? reader->format() : QString();
        };
        const QByteArray mobi = QByteArray(60, '\0') + "BOOKMOBI";
        QCOMPARE(formatOf("epub", "PK\x03\x04..."), QStringLiteral("epub"));
        QCOMPARE(formatOf("cbz", "PK\x03\x04..."), QStringLiteral("cbz"));
        QCOMPARE(formatOf("pdf", "%PDF-1.4"), QStringLiteral("pdf"));
        QCOMPARE(formatOf("epub", "%PDF-1.4"), QStringLiteral("pdf"));
        QCOMPARE(formatOf("mobi", mobi), QStringLiteral("mobi"));
        QCOMPARE(formatOf("azw", mobi), QStringLiteral("azw3"));
        QCOMPARE(formatOf("fb2", "<?xml version=\"1.0\"?><FictionBook>"), QStringLiteral("fb2"));
        QCOMPARE(formatOf("epub", "hola"), QString());
    }
};

QTEST_GUILESS_MAIN(TestEpub)
#include "tst_epub.moc"
