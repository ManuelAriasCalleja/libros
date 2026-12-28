// Los lectores de mobi, fb2, PDF y cómics, con ficheros hechos al vuelo, buenos y estropeados.

#include "../../core/tests/TimeLimit.hpp"
#include "EpubBuilder.hpp"
#include "OemText.hpp"
#include "OpfParser.hpp"
#include "PdfInfo.hpp"
#include "RarIndex.hpp"
#include "Readers.hpp"
#include "libros/FileNames.hpp"
#include "libros/Resolve.hpp"

#include <QBuffer>
#include <QElapsedTimer>
#include <QTest>
#include <QtEndian>

#include <zlib.h>

using namespace libros;
using namespace libros::test;

namespace {

void be16(QByteArray &out, quint32 v)
{
    const quint16 x = qToBigEndian(quint16(v));
    out.append(reinterpret_cast<const char *>(&x), 2);
}

void be32(QByteArray &out, quint32 v)
{
    const quint32 x = qToBigEndian(v);
    out.append(reinterpret_cast<const char *>(&x), 4);
}

using Exth = QList<std::pair<quint32, QByteArray>>;

QByteArray makeMobi(const QByteArray &name, const Exth &exth, quint32 encoding = 65001, quint16 encryption = 0)
{
    QByteArray block("EXTH");
    QByteArray records;
    for (const auto &[type, data] : exth) {
        be32(records, type);
        be32(records, quint32(8 + data.size()));
        records += data;
    }
    be32(block, quint32(12 + records.size()));
    be32(block, quint32(exth.size()));
    block += records;

    QByteArray r; // registro 0
    be16(r, 1);
    be16(r, 0);
    be32(r, 0);
    be16(r, 1);
    be16(r, 4096);
    be16(r, encryption);
    be16(r, 0);
    r += "MOBI";
    be32(r, 232); // longitud de la cabecera
    be32(r, 2);
    be32(r, encoding);
    r += QByteArray(84 - r.size(), '\0');
    be32(r, quint32(16 + 232 + block.size())); // dónde está el título
    be32(r, quint32(name.size()));
    r += QByteArray(108 - r.size(), '\0');
    be32(r, 1); // la primera imagen es el registro 1
    r += QByteArray(128 - r.size(), '\0');
    be32(r, 0x40);
    r += QByteArray(16 + 232 - r.size(), '\0');
    r += block + name;

    const QByteArray image("\xFF\xD8\xFF imagen", 10);
    QByteArray out(60, '\0');
    out += "BOOKMOBI";
    out += QByteArray(8, '\0');
    be16(out, 2);
    const quint32 first = 78 + 16;
    be32(out, first);
    be32(out, 0);
    be32(out, first + quint32(r.size()));
    be32(out, 0);
    return out + r + image;
}

QByteArray number32(quint32 v)
{
    QByteArray out;
    be32(out, v);
    return out;
}

ReadResult readWith(const std::unique_ptr<FormatReader> &reader, QByteArray data)
{
    QBuffer buffer(&data);
    buffer.open(QIODevice::ReadOnly);
    return reader->read(buffer);
}

formats::PdfInfo pdfInfo(QByteArray data)
{
    QBuffer buffer(&data);
    buffer.open(QIODevice::ReadOnly);
    return formats::readPdfInfo(buffer);
}

// Un PDF con el índice en tabla, como los de siempre.
QByteArray tablePdf(const QByteArray &info, const QByteArray &trailerExtra = {})
{
    QByteArray out("%PDF-1.4\n");
    const qsizetype one = out.size();
    out += "1 0 obj\n<< /Type /Catalog >>\nendobj\n";
    const qsizetype two = out.size();
    out += "2 0 obj\n<< " + info + " >>\nendobj\n";
    const qsizetype xref = out.size();
    out += "xref\n0 3\n0000000000 65535 f \n";
    for (const qsizetype at : { one, two })
        out += QByteArray::number(at).rightJustified(10, '0') + " 00000 n \n";
    out += "trailer\n<< /Size 3 /Root 1 0 R /Info 2 0 R " + trailerExtra + " >>\nstartxref\n" + QByteArray::number(xref)
        + "\n%%EOF\n";
    return out;
}

QByteArray flate(const QByteArray &data)
{
    uLongf size = compressBound(uLong(data.size()));
    QByteArray out(qsizetype(size), '\0');
    compress(reinterpret_cast<Bytef *>(out.data()), &size, reinterpret_cast<const Bytef *>(data.constData()),
        uLong(data.size()));
    out.resize(qsizetype(size));
    return out;
}

// Un PDF moderno: el índice es un flujo con filtro de PNG y los objetos van dentro de otro.
QByteArray streamPdf(const QByteArray &info)
{
    QByteArray out("%PDF-1.5\n");
    const QByteArray objects = "1 0 2 22 " + QByteArray("<< /Type /Catalog >>  ") + "<< " + info + " >>";
    const QByteArray packed = flate(objects);
    const qsizetype three = out.size();
    out += "3 0 obj\n<< /Type /ObjStm /N 2 /First 9 /Filter /FlateDecode /Length " + QByteArray::number(packed.size())
        + " >>\nstream\r\n" + packed + "\r\nendstream\nendobj\n";
    const qsizetype four = out.size();
    QByteArray rows, previous(4, '\0');
    const auto row = [&](int type, int middle, int last) {
        QByteArray r;
        r += char(type);
        r += char(middle >> 8);
        r += char(middle);
        r += char(last);
        rows += char(2); // filtro «arriba»
        for (int i = 0; i < 4; ++i)
            rows += char(uchar(r[i]) - uchar(previous[i]));
        previous = r;
    };
    row(0, 0, 0);
    row(2, 3, 0);
    row(2, 3, 1);
    row(1, int(three), 0);
    row(1, int(four), 0);
    const QByteArray index = flate(rows);
    out += "4 0 obj\n<< /Type /XRef /Size 5 /W [1 2 1] /Root 1 0 R /Info 2 0 R /Filter /FlateDecode "
           "/DecodeParms << /Predictor 12 /Columns 4 >> /Length "
        + QByteArray::number(index.size()) + " >>\nstream\n" + index + "\nendstream\nendobj\nstartxref\n"
        + QByteArray::number(four) + "\n%%EOF";
    return out;
}

ResolvedBook resolvePdf(const QString &path, const QString &title, const QString &author, const QStringList &known = {})
{
    BookMetadata m;
    m.weak = true;
    m.title = title;
    if (!author.isEmpty())
        m.contributors.append({ author, {}, Role::Author });
    return resolveBook(m, std::nullopt, {}, path, [&](const QString &key) { return known.contains(key); });
}

QString authorOf(const ResolvedBook &b) { return b.people.isEmpty() ? QString() : b.people.first().first.display; }

} // namespace

class TestFormats : public QObject {
    Q_OBJECT

private slots:
    void mobi()
    {
        const QByteArray data = makeMobi("Niebla",
            { { 100, "Ferrán, Julio" }, { 100, "Eva Nadal & Ana Gil" }, { 101, "Inventada" },
                { 103, "<p>Un faro.</p>" }, { 104, "0-306-40615-2" }, { 105, "Mar, Viajes" }, { 106, "1985-04-23" },
                { 503, "Niebla azul (Spanish Edition)" }, { 524, "es" }, { 201, number32(0) } });
        const auto reader = formats::makeMobiReader();
        const ReadResult r = readWith(reader, data);
        QVERIFY(r.readable && !r.issue);
        const BookMetadata &m = r.metadata;
        QCOMPARE(m.title, QStringLiteral("Niebla azul"));
        QCOMPARE(m.contributors.size(), 3);
        QCOMPARE(m.contributors[0].name, QStringLiteral("Ferrán, Julio"));
        QCOMPARE(m.contributors[2].name, QStringLiteral("Ana Gil"));
        QCOMPARE(m.publisher, QStringLiteral("Inventada"));
        QCOMPARE(m.description, QStringLiteral("Un faro."));
        QCOMPARE(m.isbn, QStringLiteral("9780306406157"));
        QCOMPARE(m.tags, (QStringList { QStringLiteral("Mar"), QStringLiteral("Viajes") }));
        QCOMPARE(m.date, QStringLiteral("1985-04-23"));
        QCOMPARE(m.language, QStringLiteral("es"));
        QCOMPARE(m.coverPath, QStringLiteral("1"));
        QByteArray copy = data;
        QBuffer buffer(&copy);
        buffer.open(QIODevice::ReadOnly);
        QVERIFY(reader->cover(buffer, m.coverPath).startsWith("\xFF\xD8\xFF"));
        QVERIFY(reader->cover(buffer, QStringLiteral("99")).isEmpty());
    }

    void mobiVariants()
    {
        const auto reader = formats::makeMobiReader();
        // Windows-1252, sin título en el EXTH, y con el autor delante.
        ReadResult r = readWith(reader, makeMobi("Julio Ferr\xE1n - La ni\xF1""a \x93sola\x94", { { 100, "Julio Ferr\xE1n" } }, 1252));
        QCOMPARE(r.metadata.title, QStringLiteral("La niña “sola”"));
        r = readWith(reader, makeMobi("Ferr\xC3\xA1n, Julio - Niebla", { { 100, "Julio Ferr\xC3\xA1n" } }));
        QCOMPARE(r.metadata.title, QStringLiteral("Niebla"));
        // Protegido: se sabe qué es, y se avisa.
        r = readWith(reader, makeMobi("Niebla", { { 100, "Ana" } }, 65001, 2));
        QCOMPARE(r.issue, std::optional(IssueType::Protected));
        QCOMPARE(r.metadata.title, QStringLiteral("Niebla"));
        // PalmDOC, sin cabecera MOBI: se cataloga por el nombre.
        QByteArray palm = makeMobi("Niebla", {});
        palm.replace(palm.indexOf("MOBI", 70), 4, "XXXX");
        r = readWith(reader, palm);
        QVERIFY(r.readable && r.metadata.title.isEmpty());
    }

    void fb2()
    {
        const QByteArray data
            = "<?xml version=\"1.0\" encoding=\"utf-8\"?><FictionBook xmlns:l=\"http://www.w3.org/1999/xlink\"><description>"
              "<title-info><genre>sf</genre><author><first-name>Julio</first-name><middle-name>A.</middle-name>"
              "<last-name>Ferrán</last-name></author><author><nickname>Zeta</nickname></author>"
              "<book-title>Niebla</book-title><annotation><p>Un faro.</p></annotation>"
              "<date value=\"1985-04-23\">abril</date><coverpage><image l:href=\"#c.jpg\"/></coverpage><lang>es</lang>"
              "<translator><first-name>Eva</first-name><last-name>Nadal</last-name></translator>"
              "<sequence name=\"Faros\" number=\"2\"/></title-info>"
              "<src-title-info><book-title>Fog</book-title></src-title-info>"
              "<publish-info><publisher>Inventada</publisher><year>1990</year><isbn>0306406152</isbn></publish-info>"
              "</description><body><p>Hola</p></body><binary id=\"c.jpg\">/9j/4A==</binary></FictionBook>";
        const auto reader = formats::makeFb2Reader();
        const ReadResult r = readWith(reader, data);
        QVERIFY(r.readable && !r.issue);
        const BookMetadata &m = r.metadata;
        QCOMPARE(m.title, QStringLiteral("Niebla"));
        QCOMPARE(m.contributors.size(), 3);
        QCOMPARE(m.contributors[0].name, QStringLiteral("Julio A. Ferrán"));
        QCOMPARE(m.contributors[0].fileAs, QStringLiteral("Ferrán, Julio A."));
        QCOMPARE(m.contributors[1].name, QStringLiteral("Zeta"));
        QCOMPARE(m.contributors[2].role, Role::Translator);
        QCOMPARE(m.series, QStringLiteral("Faros"));
        QCOMPARE(m.seriesIndex, std::optional(2.0));
        QCOMPARE(m.date, QStringLiteral("1985-04-23"));
        QCOMPARE(m.publisher, QStringLiteral("Inventada"));
        QCOMPARE(m.isbn, QStringLiteral("9780306406157"));
        QByteArray copy = data;
        QBuffer buffer(&copy);
        buffer.open(QIODevice::ReadOnly);
        QCOMPARE(reader->cover(buffer, m.coverPath), QByteArray("\xFF\xD8\xFF\xE0", 4));
        // Roto después de la descripción: no hace falta leer más.
        QVERIFY(!readWith(reader, data.left(data.indexOf("<body>") + 8)).issue);
        QVERIFY(!readWith(reader, "<?xml version=\"1.0\"?><FictionBook><description><mal").readable);
    }

    void comic()
    {
        const QByteArray data = ZipBuilder()
                                    .add(QStringLiteral("ComicInfo.xml"),
                                        "<ComicInfo><Series>Faros</Series><Number>3</Number><Writer>Julio Ferrán, Eva Nadal</Writer>"
                                        "<Penciller>Ana Gil</Penciller><Year>1999</Year><LanguageISO>es</LanguageISO>"
                                        "<Pages><Page Image=\"0\"/></Pages></ComicInfo>")
                                    .add(QStringLiteral("01.jpg"), "x")
                                    .build();
        const auto reader = formats::makeCbzReader();
        const BookMetadata m = readWith(reader, data).metadata;
        QCOMPARE(m.title, QStringLiteral("Faros 3"));
        QCOMPARE(m.contributors.size(), 3);
        QCOMPARE(m.contributors[2].role, Role::Illustrator);
        QCOMPARE(m.date, QStringLiteral("1999"));
        QVERIFY(readWith(reader, ZipBuilder().add(QStringLiteral("01.jpg"), "x").build()).readable);
        QVERIFY(!readWith(reader, "PK\x03\x04roto").readable);
    }

    void pdf_data()
    {
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("author");
        const auto row = [](const char *name, const QByteArray &data, const QString &title, const QString &author) {
            QTest::newRow(name) << data << title << author;
        };
        const QString niebla = QStringLiteral("Niebla"), ana = QStringLiteral("Ana");
        row("tabla", tablePdf("/Title (Niebla) /Author (Ana)"), niebla, ana);
        row("flujos", streamPdf("/Title (Niebla) /Author (Ana)"), niebla, ana);
        row("utf-16", tablePdf("/Title <FEFF004E00691EBF> /Author (Ana)"), QStringLiteral("Niế"), ana);
        row("escapes", tablePdf("/Title (Ni\\(e\\)b\\154a \\(a\\\\b\\)) /Author (A(n)a)"), QStringLiteral("Ni(e)bla (a\\b)"), QStringLiteral("A(n)a"));
        row("acentos", tablePdf("/Title (Canci\xF3n \x8Dsola\x8E) /Author (Ana)"), QStringLiteral("Canción “sola”"), ana);
        row("nombres raros", tablePdf("/Otro [1 (x) << /Y /Z#20W >>] /Ti#74le (Niebla) /Author (Ana)"), niebla, ana);
        row("cifrado", tablePdf("/Title (zzz) /Author (zzz)", "/Encrypt 1 0 R"), QString(), QString());
        row("sin datos", tablePdf("/Producer (x)"), QString(), QString());
        row("referencia en círculo", tablePdf("/Title 2 0 R /Author (Ana)"), QString(), QString());
        row("basura", QByteArray(3000, 'z'), QString(), QString());
        row("vacío", QByteArray(), QString(), QString());
    }

    void pdf()
    {
        QFETCH(QByteArray, data);
        QFETCH(QString, title);
        QFETCH(QString, author);
        const formats::PdfInfo info = pdfInfo(data);
        QCOMPARE(info.title, title);
        if (!title.isEmpty())
            QCOMPARE(info.author, author);
    }

    // Estropeados al azar: ni se cuelga ni se sale de donde debe (con los detectores activados).
    // Un fichero hecho a propósito no tira el programa, ni lo deja pensando, ni llena la memoria.
    void hostileXml_data()
    {
        QTest::addColumn<QByteArray>("metadata");
        const auto repeated = [](const QByteArray &s, int n) { return s.repeated(n); };
        QTest::newRow("muy anidado") << "<dc:title>T" + repeated("<b>", 300000) + "</dc:title>";
        QTest::newRow("anidado en la descripción") << "<dc:title>T</dc:title><dc:description>" + repeated("<p>", 300000);
        QByteArray attributes("<dc:title");
        for (int i = 0; i < 120000; ++i)
            attributes += " a" + QByteArray::number(i) + "='1'";
        QTest::newRow("muchos atributos") << attributes + ">T</dc:title>";
        QByteArray tags;
        for (int i = 0; i < 60000; ++i)
            tags += "<dc:subject>e" + QByteArray::number(i) + "</dc:subject>";
        QTest::newRow("muchas etiquetas") << "<dc:title>T</dc:title>" + tags;
        QByteArray refined;
        for (int i = 0; i < 20000; ++i)
            refined += "<dc:creator id='c" + QByteArray::number(i) + "'>A" + QByteArray::number(i) + "</dc:creator><meta refines='#c"
                + QByteArray::number(i) + "' property='role'>aut</meta>";
        QTest::newRow("muchos autores afinados") << "<dc:title>T</dc:title>" + refined;
        QTest::newRow("un título de megas") << "<dc:title>" + repeated("Título largo ", 250000) + "</dc:title>";
        QTest::newRow("entidades") << QByteArray("<dc:title>&lt;&#60;&noexiste;&#x41;</dc:title>") + repeated("&nbsp;", 200000);
    }

    void hostileXml()
    {
        QFETCH(QByteArray, metadata);
        EpubOptions o;
        o.metadata = metadata;
        const auto epub = formats::makeEpubReader();
        QElapsedTimer timer;
        timer.start();
        const ReadResult r = readWith(epub, makeEpub(o));
        const ResolvedBook book = resolveBook(r.metadata, std::nullopt, {}, QStringLiteral("x.epub"), [](const QString &) { return false; });
        QVERIFY(book.title.size() <= 1000 && book.people.size() <= 200 && book.current.tags.size() <= 200);
        QVERIFY2(timer.elapsed() < allowed(4000), qPrintable(QString::number(timer.elapsed())));
        // Lo mismo, en los demás que llevan XML.
        timer.start();
        readWith(formats::makeFb2Reader(), "<FictionBook><description><title-info><book-title>" + metadata + "</book-title><annotation>" + metadata);
        ZipBuilder zip;
        zip.add(QStringLiteral("ComicInfo.xml"), "<ComicInfo><Title>" + metadata + "</Title></ComicInfo>");
        readWith(formats::makeCbzReader(), zip.build());
        QVERIFY2(timer.elapsed() < allowed(8000), qPrintable(QString::number(timer.elapsed())));
    }

    // Un cómic cuyos datos van comprimidos de otra forma no está estropeado; con contraseña, está protegido.
    void comicsWithOddDetails()
    {
        const auto cbz = formats::makeCbzReader();
        const auto patched = [](int offset, char value) {
            QByteArray data = ZipBuilder().add(QStringLiteral("ComicInfo.xml"), "<ComicInfo><Title>T</Title></ComicInfo>")
                                  .add(QStringLiteral("1.jpg"), "imagen").build();
            // En el índice, que es lo que se mira.
            data[data.indexOf("PK\x01\x02") + offset] = value;
            return data;
        };
        const ReadResult lzma = readWith(cbz, patched(10, 14));
        QVERIFY(lzma.readable && !lzma.issue);
        const ReadResult locked = readWith(cbz, patched(8, 1));
        QVERIFY(locked.readable);
        QVERIFY(locked.issue == IssueType::Protected);
        QCOMPARE(readWith(cbz, patched(10, 8)).metadata.title, QStringLiteral("T"));
    }

    // Lo que se lee del PDF entre todas sus partes tiene un tope, y las vacías no se leen una a una.
    void hostilePdf()
    {
        QByteArray empty("%PDF-1.4\n");
        const qsizetype xref = empty.size();
        empty += "xref\n";
        for (int i = 0; i < 90000; ++i)
            empty += "0 0\n";
        empty += "trailer\n<< /Size 1 >>\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF";
        QElapsedTimer timer;
        timer.start();
        pdfInfo(empty);
        QVERIFY2(timer.elapsed() < allowed(2000), qPrintable(QString::number(timer.elapsed())));
        // Muchas secciones que se descomprimen en megas, con filas de un octeto.
        QByteArray bomb("%PDF-1.5\n");
        const QByteArray zeros = flate(QByteArray(20 * 1024 * 1024, '\0'));
        qsizetype previous = 0;
        for (int i = 0; i < 40; ++i) {
            const qsizetype at = bomb.size();
            bomb += QByteArray::number(i + 1) + " 0 obj\n<< /Type /XRef /Size 2 /W [1 0 0] /Filter /FlateDecode /DecodeParms << /Predictor 12 /Columns 1 >> "
                + (previous ? "/Prev " + QByteArray::number(previous) : QByteArray()) + " /Length " + QByteArray::number(zeros.size())
                + " >>\nstream\n" + zeros + "\nendstream\nendobj\n";
            previous = at;
        }
        bomb += "startxref\n" + QByteArray::number(previous) + "\n%%EOF";
        timer.start();
        pdfInfo(bomb);
        QVERIFY2(timer.elapsed() < allowed(5000), qPrintable(QString::number(timer.elapsed())));
        // Un título lleno de «(1)(1)(1)…» no tarda segundos en limpiarse.
        timer.start();
        resolvePdf(QStringLiteral("x.pdf"), QStringLiteral("(1)").repeated(20000), {});
        QVERIFY2(timer.elapsed() < allowed(1000), qPrintable(QString::number(timer.elapsed())));
    }

    // Defectos corrientes, que no son motivo para quedarse sin los datos.
    void commonXmlDefects_data()
    {
        QTest::addColumn<QByteArray>("xml");
        const QByteArray body = "<package xmlns='http://www.idpf.org/2007/opf'><metadata><dc:title xmlns:dc='x'>Canción</dc:title>"
                                "<dc:creator opf:role='aut'>Eva Nadal</dc:creator></metadata></package>";
        QByteArray latin = QString::fromUtf8(body).toLatin1();
        QTest::newRow("espacio delante") << "\n  <?xml version='1.0'?>" + body;
        QTest::newRow("marca doble") << "\xEF\xBB\xBF\xEF\xBB\xBF<?xml version='1.0'?>" + body;
        QTest::newRow("versión 1.1") << "<?xml version='1.1'?>" + body;
        QTest::newRow("codificación inventada") << "<?xml version='1.0' encoding='utf-8-ansi'?>" + body;
        QTest::newRow("dice UTF-16 y no lo es") << "<?xml version='1.0' encoding='utf-16'?>" + body;
        QTest::newRow("dice UTF-8 y es Latin-1") << "<?xml version='1.0' encoding='utf-8'?>" + latin;
        QTest::newRow("dice Latin-1") << "<?xml version='1.0' encoding='iso-8859-1'?>" + latin;
        QTest::newRow("dice Windows-1252") << "<?xml version='1.0' encoding='windows-1252'?>" + latin;
        QTest::newRow("sin declarar nada") << body;
        const QString text = QStringLiteral("<?xml version='1.0' encoding='utf-16'?>") + QString::fromUtf8(body);
        QTest::newRow("UTF-16 con marca") << "\xFF\xFE" + QByteArray(reinterpret_cast<const char *>(text.utf16()), text.size() * 2);
        QTest::newRow("una letra de control") << QByteArray(body).replace("Eva ", "Ev\x1B" "a ");
        QTest::newRow("un & suelto") << QByteArray(body).replace("Nadal</dc", "Nadal</dc").replace("<metadata>", "<metadata><dc:publisher>Pan & Rosas</dc:publisher>");
    }

    void commonXmlDefects()
    {
        QFETCH(QByteArray, xml);
        const formats::OpfDocument doc = formats::parseOpf(xml);
        QVERIFY2(doc.complete, qPrintable(doc.error));
        QCOMPARE(doc.metadata.title, QStringLiteral("Canción"));
        QCOMPARE(doc.metadata.contributors.size(), 1);
        QCOMPARE(doc.metadata.contributors.first().name, QStringLiteral("Eva Nadal"));
    }

    void russianFb2_data()
    {
        QTest::addColumn<QByteArray>("data");
        const QByteArray tail = "</book-title></title-info></description></FictionBook>";
        QTest::newRow("windows-1251") << QByteArray("<?xml version=\"1.0\" encoding=\"windows-1251\"?><FictionBook><description><title-info><book-title>\xCC\xE0\xFF\xEA") + tail;
        QTest::newRow("koi8-r") << QByteArray("<?xml version=\"1.0\" encoding=\"koi8-r\"?><FictionBook><description><title-info><book-title>\xED\xC1\xD1\xCB") + tail;
        QTest::newRow("utf-8") << QByteArray("<?xml version=\"1.0\" encoding=\"utf-8\"?><FictionBook><description><title-info><book-title>Маяк") + tail;
    }

    void russianFb2()
    {
        QFETCH(QByteArray, data);
        QCOMPARE(readWith(formats::makeFb2Reader(), data).metadata.title, QStringLiteral("Маяк"));
    }

    void fb2Details()
    {
        const ReadResult r = readWith(formats::makeFb2Reader(),
            "<FictionBook xmlns:l='x'><description><title-info><book-title>T</book-title>"
            "<sequence name='Faros' number='2'/><sequence name='Biblioteca Inventada'/>"
            "<annotation><p>Primero.</p><p>Segundo.</p></annotation></title-info></description></FictionBook>");
        QCOMPARE(r.metadata.series, QStringLiteral("Faros"));
        QCOMPARE(r.metadata.seriesIndex, std::optional(2.0));
        QCOMPARE(r.metadata.description, QStringLiteral("Primero.\nSegundo."));
    }

    void opfDetails()
    {
        const auto parse = [](const QByteArray &metadata, const QByteArray &manifest = {}, const QByteArray &guide = {}) {
            return formats::parseOpf("<package><metadata>" + metadata + "</metadata><manifest>" + manifest + "</manifest><guide>" + guide
                + "</guide></package>").metadata;
        };
        // Autores con entidades dobles, y papeles con la palabra entera.
        BookMetadata m = parse("<dc:creator>Julio Ferr&amp;aacute;n</dc:creator><dc:creator opf:role='Author'>Eva</dc:creator>"
                               "<dc:creator opf:role='Traductor'>Ana</dc:creator><dc:creator opf:role='bkp'>calibre</dc:creator>");
        QCOMPARE(m.contributors.size(), 3);
        QCOMPARE(m.contributors[0].name, QStringLiteral("Julio Ferrán"));
        QCOMPARE(m.contributors[2].role, Role::Translator);
        QCOMPARE(parse("<dc:creator>Ana &amp;amp; Eva</dc:creator>").contributors.size(), 2);
        // Series.
        m = parse("<meta property='belongs-to-collection' id='a'>Editorial</meta><meta refines='#a' property='group-position'>45</meta>"
                  "<meta name='calibre:series' content='Faros'/><meta name='calibre:series_index' content='2'/>");
        QCOMPARE(m.series, QStringLiteral("Faros"));
        QCOMPARE(m.seriesIndex, std::optional(2.0));
        m = parse("<meta property='belongs-to-collection' id='a'>Editorial</meta><meta refines='#a' property='collection-type'>set</meta>"
                  "<meta refines='#a' property='group-position'>45</meta><meta property='belongs-to-collection' id='b'>Faros</meta>"
                  "<meta refines='#b' property='collection-type'>series</meta><meta refines='#b' property='group-position'>3</meta>");
        QCOMPARE(m.series, QStringLiteral("Faros"));
        QCOMPARE(m.seriesIndex, std::optional(3.0));
        QVERIFY(!parse("<meta name='calibre:series' content='F'/><meta name='calibre:series_index' content='nan'/>").seriesIndex);
        // Lo que no es un ISBN.
        QCOMPARE(parse("<dc:identifier opf:scheme='uuid'>0306406152</dc:identifier><dc:identifier>1262304615</dc:identifier>"
                       "<dc:identifier opf:scheme='ISBN'>0306406152</dc:identifier>").isbn, QStringLiteral("9780306406157"));
        QCOMPARE(parse("<dc:identifier>0306406152</dc:identifier>").isbn, QString());
        QCOMPARE(parse("<dc:identifier>0-306-40615-2</dc:identifier>").isbn, QStringLiteral("9780306406157"));
        // La portada, siempre la misma.
        const QByteArray images = "<item id='x1' href='img/backcover.jpg' media-type='image/jpeg'/><item id='x2' href='img/contraportada.jpg' media-type='image/jpeg'/>"
                                  "<item id='x3' href='img/a-cover-thumb.jpg' media-type='image/jpeg'/><item id='x4' href='img/cover.jpg' media-type='image/jpeg'/>"
                                  "<item id='x5' href='img/lamina.jpg' media-type='image/jpeg'/><item id='x6' href='img/cover2.jpg' media-type='image/jpeg'/>";
        QCOMPARE(parse({}, "<item id='x1' href='img/backcover.jpg' media-type='image/jpeg'/><item id='x2' href='img/contraportada.jpg' "
                           "media-type='image/jpeg'/>").coverPath, QString());
        QCOMPARE(parse({}, images).coverPath, QStringLiteral("img/cover.jpg"));
        QCOMPARE(parse("<meta name='cover' content='x5'/>", images).coverPath, QStringLiteral("img/lamina.jpg"));
        QCOMPARE(parse("<meta name='cover' content='img/lamina.jpg'/>", images).coverPath, QStringLiteral("img/lamina.jpg"));
        QCOMPARE(parse({}, "<item id='x5' href='img/lamina.jpg' media-type='image/jpeg'/>", "<reference type='cover' href='img/lamina.jpg'/>").coverPath,
            QStringLiteral("img/lamina.jpg"));
        // La ruta del OPF.
        QCOMPARE(formats::opfPathFromContainer("<container><rootfiles><rootfile full-path='/OEBPS\\co.opf'/></rootfiles></container>"),
            QStringLiteral("OEBPS/co.opf"));
    }

    void mobiDetails()
    {
        const auto reader = formats::makeMobiReader();
        ReadResult r = readWith(reader, makeMobi("T", { { 100, "Julio Ferr&aacute;n; Eva Nadal" }, { 503, QByteArray("El faro\0\x1B", 9) } }));
        QCOMPARE(r.metadata.contributors.size(), 2);
        QCOMPARE(r.metadata.contributors[0].name, QStringLiteral("Julio Ferrán"));
        const ResolvedBook book = resolveBook(r.metadata, std::nullopt, {}, QStringLiteral("x.mobi"), [](const QString &) { return false; });
        QCOMPARE(book.title, QStringLiteral("El faro"));
        // Dice que hay más registros de los que hay: lo leído vale.
        QByteArray data = makeMobi(QByteArray(), { { 503, "El faro" } });
        const qsizetype exth = data.indexOf("EXTH");
        data[exth + 11] = char(50);
        data.truncate(data.indexOf("El faro") + 7);
        r = readWith(reader, data);
        QVERIFY(r.readable);
        QCOMPARE(r.metadata.title, QStringLiteral("El faro"));
    }

    // Nombres de dentro de los comprimidos, con la página de códigos de quien los hizo.
    void oldNamesInsideArchives()
    {
        QCOMPARE(formats::decodeOem("Canci\xA2n del faro.doc"), QStringLiteral("Canción del faro.doc"));
        QCOMPARE(formats::decodeOem("Ni\xA4" "ez.doc"), QStringLiteral("Niñez.doc"));
        QCOMPARE(formats::decodeOem("Canci\xF3n.doc"), QStringLiteral("Canción.doc"));
        QCOMPARE(formats::decodeOem("Canción.doc"), QStringLiteral("Canción.doc"));
        // Un rar de los de antes, con el nombre corriente y el Unicode.
        const QByteArray name = QByteArray("Canci\xA2n.doc") + '\0' + QByteArray("\x00\x00" "Canc" "\x00" "i\xF3n." "\x00" "doc", 15);
        QByteArray file(32, '\0');
        file[2] = char(0x74);
        file[3] = char(0x04);
        file[4] = char(0x02); // Unicode, y con contraseña
        file[5] = char(32 + name.size());
        file[26] = char(name.size());
        QByteArray data = QByteArray("Rar!\x1A\x07\x00", 7) + QByteArray("\0\0\x73\0\0\x0D\0\0\0\0\0\0\0", 13) + file + name + QByteArray("\0\0\x7B\0\0\x07\0", 7);
        QBuffer buffer(&data);
        buffer.open(QIODevice::ReadOnly);
        const formats::RarIndex index = formats::readRarIndex(buffer, 10);
        QCOMPARE(index.names, QStringList { QStringLiteral("Canción.doc") });
        QVERIFY(index.passwords);
    }

    void zipWithAMisleadingComment()
    {
        ZipBuilder zip;
        zip.add(QStringLiteral("ComicInfo.xml"), "<ComicInfo><Title>T</Title></ComicInfo>");
        QByteArray data = zip.build();
        for (const char filler : { 'x', '\0' }) {
            const QByteArray comment = QByteArray("PK\x05\x06", 4) + QByteArray(40, filler);
            data[data.size() - 2] = char(comment.size());
            QCOMPARE(readWith(formats::makeCbzReader(), data + comment).metadata.title, QStringLiteral("T"));
        }
        // Que el comentario acabe pareciendo un final, con la cuenta justa: el de verdad está antes.
        const QByteArray liar = QByteArray("PK\x05\x06", 4) + QByteArray(4, '\0') + QByteArray("\x05\x00\x05\x00", 4) + QByteArray(10, '\x7F');
        data[data.size() - 2] = char(liar.size());
        QByteArray tail = liar;
        tail[20] = 0;
        tail[21] = 0;
        QCOMPARE(readWith(formats::makeCbzReader(), data + tail).metadata.title, QStringLiteral("T"));
    }

    void textThatWasUtf8()
    {
        // UTF-8 leído como Windows-1252, donde las mayúsculas con tilde dan signos que no están en Latin-1.
        QCOMPARE(repairEncoding(QStringLiteral("CanciÃ³n del Ã¡guila y la Ã‰poca")), QStringLiteral("Canción del águila y la Época"));
        QCOMPARE(repairEncoding(QStringLiteral("SÃO PAULO")), QStringLiteral("SÃO PAULO"));
    }

    void randomDamageIsSurvived()
    {
        const auto mobi = formats::makeMobiReader();
        const auto fb2 = formats::makeFb2Reader();
        const auto cbz = formats::makeCbzReader();
        const QList<QByteArray> good { makeMobi("Niebla", { { 100, "Ana" }, { 201, number32(0) }, { 105, "a,b" } }),
            tablePdf("/Title (Niebla) /Author (Ana)"), streamPdf("/Title (Niebla) /Author (Ana)"),
            "<FictionBook><description><title-info><book-title>A</book-title></title-info></description></FictionBook>",
            ZipBuilder().add(QStringLiteral("ComicInfo.xml"), "<ComicInfo><Title>A</Title></ComicInfo>").build() };
        quint32 seed = 4242;
        const auto next = [&](quint32 limit) {
            seed = seed * 1664525 + 1013904223;
            return (seed >> 8) % limit;
        };
        for (const QByteArray &original : good) {
            for (int i = 0; i < 4000; ++i) {
                QByteArray bad = original;
                for (int j = 0; j < 6; ++j)
                    bad[qsizetype(next(quint32(bad.size())))] = char(next(256));
                if (next(10) == 0)
                    bad.truncate(qsizetype(next(quint32(bad.size()))));
                pdfInfo(bad);
                for (const FormatReader *reader : { mobi.get(), fb2.get(), cbz.get() }) {
                    QBuffer buffer(&bad);
                    buffer.open(QIODevice::ReadOnly);
                    reader->read(buffer);
                    buffer.seek(0);
                    reader->cover(buffer, QString::number(next(5)));
                }
            }
        }
    }

    // Lo que dice un PDF solo confirma: nunca sustituye al nombre del fichero.
    void pdfOnlyConfirms()
    {
        ResolvedBook b = resolvePdf(QStringLiteral("Ferrán, Julio - Niebla.pdf"), QStringLiteral("Microsoft Word - niebla2.doc"),
            QStringLiteral("Administrador"));
        QCOMPARE(b.title, QStringLiteral("Niebla"));
        QCOMPARE(authorOf(b), QStringLiteral("Julio Ferrán"));
        QVERIFY(b.missingTitle && b.missingAuthor);
        QVERIFY(b.current.publisher.isEmpty());

        // Concuerdan: ya no es una suposición, y se recuperan las tildes.
        b = resolvePdf(QStringLiteral("Ferran, Julio - La cancion del faro.pdf"), QStringLiteral("La canción del faro"),
            QStringLiteral("Julio Ferrán"));
        QCOMPARE(b.title, QStringLiteral("La canción del faro"));
        QCOMPARE(authorOf(b), QStringLiteral("Julio Ferrán"));
        QVERIFY(!b.incomplete());

        // Sin nada que lo aclare, dice cuál es el título y cuál el autor.
        b = resolvePdf(QStringLiteral("Julio Ferrán - Niebla.pdf"), QStringLiteral("Niebla"), QString());
        QCOMPARE(b.title, QStringLiteral("Niebla"));
        QCOMPARE(authorOf(b), QStringLiteral("Julio Ferrán"));

        // El título interno es el nombre entero, mejor escrito.
        b = resolvePdf(QStringLiteral("Julio Ferr n - Ca¤as y faros - v1.0.pdf"),
            QStringLiteral("Julio Ferrán - Cañas y faros - v1.0"), QStringLiteral("Usuario"), { QStringLiteral("julio ferran") });
        QCOMPARE(b.title, QStringLiteral("Cañas y faros"));
        QCOMPARE(authorOf(b), QStringLiteral("Julio Ferrán"));

        // Todo en mayúsculas no es mejor.
        b = resolvePdf(QStringLiteral("Ferrán, Julio - La cancion.pdf"), QStringLiteral("LA CANCIÓN"), QString());
        QCOMPARE(b.title, QStringLiteral("La cancion"));

        // Un autor que el nombre no dice, solo si se conoce y el título concuerda.
        b = resolvePdf(QStringLiteral("Niebla azul.pdf"), QStringLiteral("Niebla azul"), QStringLiteral("Eva Nadal"), { QStringLiteral("eva nadal") });
        QCOMPARE(authorOf(b), QStringLiteral("Eva Nadal"));
        b = resolvePdf(QStringLiteral("Niebla azul.pdf"), QStringLiteral("Niebla azul"), QStringLiteral("Administrador"));
        QVERIFY(authorOf(b).isEmpty());
        // De dos grafías parecidas, la del autor conocido.
        b = resolvePdf(QStringLiteral("Ferran, Juli - Niebla.pdf"), QStringLiteral("Niebla"), QStringLiteral("Julio Ferrán"), { QStringLiteral("julio ferran") });
        QCOMPARE(authorOf(b), QStringLiteral("Julio Ferrán"));
    }

    void namesAreRepaired_data()
    {
        QTest::addColumn<QString>("broken");
        QTest::addColumn<QString>("fixed");
        const auto row = [](const char *a, const char *b) { QTest::newRow(a) << QString::fromUtf8(a) << QString::fromUtf8(b); };
        row("Ca\u00A4as rojas", "Cañas rojas");
        row("Poes¡a", "Poesía");
        row("Canci\u00A2n", "Canción");
        row("EdiciÃ³n", "Edición");
        row("trav\u201As", "través");
        row("Edición normal", "Edición normal");
        // Lo que no está roto no se toca.
        row("¡Hola! ¿Qué tal?", "¡Hola! ¿Qué tal?");
        row("Cuesta 5 £", "Cuesta 5 £");
        row("dos\u00A0palabras", "dos\u00A0palabras");
        row("una cosa\u00A0rara", "una cosa\u00A0rara");
        row("El c\u00A0ntico", "El cántico");
        row("Julio Ib\u00A0\u00A4ez", "Julio Ibáñez");
    }

    void namesAreRepaired()
    {
        QFETCH(QString, broken);
        QFETCH(QString, fixed);
        QCOMPARE(repairText(broken), fixed);
    }

    void guesses_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("author");
        const auto row = [](const char *p, const char *t, const char *a) {
            QTest::newRow(p) << QString::fromUtf8(p) << QString::fromUtf8(t) << QString::fromUtf8(a);
        };
        // Un título con coma no es un autor, si el autor ya se conoce.
        row("Dime adiós, Faro - Eva Nadal.mobi", "Dime adiós, Faro", "Eva Nadal");
        row("Sal, Arena - Eva Nadal & Ana Gil.mobi", "Sal, Arena", "Eva Nadal & Ana Gil");
        row("Ferrán, Julio/El faro/1155.rtf", "El faro", "Ferrán, Julio");
        row("Ferrán, Julio/1984.rtf", "1984", "Ferrán, Julio");
        row("Ferrán, Julio-El faro rojo.rtf", "El faro rojo", "Ferrán, Julio");
        row("Ferrán, Julio - Varios.zip", "Varios", "Ferrán, Julio");
        row("Varios - Ensayos de faros.zip", "Ensayos de faros", "Varios");
        row("Varia/Julio Ferr\u00A0n - Monta\u00A4as.rtf", "Montañas", "Julio Ferrán");
    }

    void guesses()
    {
        QFETCH(QString, path);
        QFETCH(QString, title);
        QFETCH(QString, author);
        const NameGuess g = guessFromPath(path, [](const QString &key) {
            return key == QLatin1String("eva nadal") || key == QLatin1String("varios") || key == QLatin1String("julio ferran");
        });
        QCOMPARE(g.title, title);
        QCOMPARE(g.author, author);
    }
};

QTEST_GUILESS_MAIN(TestFormats)
#include "tst_formats.moc"
