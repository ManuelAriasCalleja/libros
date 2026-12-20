// Normalización de texto, nombres de autor, nombres de fichero, valores y huellas.

#include "libros/AuthorNames.hpp"
#include "libros/FileNames.hpp"
#include "libros/Hash.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QBuffer>
#include <QTest>

using namespace libros;

class TestText : public QObject {
    Q_OBJECT

private slots:
    void foldRemovesAccentsCaseAndPunctuation()
    {
        QCOMPARE(fold(QStringLiteral("García Márquez, Gabriel")), QStringLiteral("garcia marquez gabriel"));
        QCOMPARE(fold(QStringLiteral("  ¡Ñandú!  ")), QStringLiteral("nandu"));
        QCOMPARE(fold(QStringLiteral("Straße Æsop Łem Ørsted")), QStringLiteral("strasse aesop lem orsted"));
        // NFC y NFD dan lo mismo.
        QCOMPARE(fold(QStringLiteral("Edición")), fold(QStringLiteral("Edición")));
        QCOMPARE(fold(QStringLiteral("¿?")), QString());
    }

    // Los textos sin tildes van por un camino más corto, que tiene que llegar al mismo sitio. Una tilde suelta al
    // final obliga a ir por el largo, y no deja nada.
    void foldIsTheSameWithAndWithoutTheShortcut()
    {
        QString all;
        for (char16_t c = 0; c < 0x80; ++c)
            all += QChar(c);
        const QChar accent(0x0301);
        QCOMPARE(fold(all), fold(all + accent));
        for (char16_t c = 0; c < 0x80; ++c) {
            const QString text = QStringLiteral("Ab") + QChar(c) + QStringLiteral("9z") + QChar(c) + QChar(c);
            QCOMPARE(fold(text), fold(text + accent));
            QCOMPARE(fold(QString(QChar(c))), fold(QString(QChar(c)) + accent));
        }
    }

    void pathKeyComparesLikeBothSystems()
    {
        QCOMPARE(pathKey(QStringLiteral("A/Edición.EPUB")), pathKey(QStringLiteral("a/edición.epub")));
        QVERIFY(pathKey(QStringLiteral("a/edición.epub")) != pathKey(QStringLiteral("a/edicion.epub")));
    }

    void matchExpressionIsSafe()
    {
        QCOMPARE(matchExpression(QStringLiteral("garcía marq")), QStringLiteral("\"garcia\"* \"marq\"*"));
        QCOMPARE(matchExpression(QStringLiteral("AND \"OR\" (NEAR*")), QStringLiteral("\"and\"* \"or\"* \"near\"*"));
        QCOMPARE(matchExpression(QStringLiteral(" -- ")), QString());
    }

    void titleSortKeySkipsArticles()
    {
        QCOMPARE(titleSortKey(QStringLiteral("El faro"), QStringLiteral("es")), QStringLiteral("faro"));
        QCOMPARE(titleSortKey(QStringLiteral("The Lighthouse"), QStringLiteral("en")), QStringLiteral("lighthouse"));
        QCOMPARE(titleSortKey(QStringLiteral("Las Nubes"), QStringLiteral("en")), QStringLiteral("las nubes"));
        QCOMPARE(titleSortKey(QStringLiteral("El"), QStringLiteral("es")), QStringLiteral("el"));
        QCOMPARE(moveTrailingArticle(QStringLiteral("Sombra del faro, La")),
            QStringLiteral("La Sombra del faro"));
    }

    void htmlIsStripped()
    {
        QCOMPARE(stripHtml(QStringLiteral("<p>Uno&nbsp;&amp; dos</p><p>tres<br/>cuatro</p>")),
            QStringLiteral("Uno & dos\ntres\ncuatro"));
        QCOMPARE(stripHtml(QStringLiteral("P&auml;ivi &iuml; &middot; &Ccedil; &ordm; canci&oacute;n &#8212; &#x41;")),
            QStringLiteral("Päivi ï · Ç º canción — A"));
        QCOMPARE(decodeEntities(QStringLiteral("a & b &noexiste; &#0; &#xD800; &amp;amp; &thetasym; &AElig;")),
            QStringLiteral("a & b &noexiste; &#0; &#xD800; &amp; ϑ Æ"));
        QCOMPARE(stripHtml(QStringLiteral("&amp;lt;no es una etiqueta&amp;gt;")),
            QStringLiteral("&lt;no es una etiqueta&gt;"));
    }

    void authorNames_data()
    {
        QTest::addColumn<QString>("raw");
        QTest::addColumn<QString>("display");
        QTest::addColumn<QString>("sort");
        QTest::addColumn<QString>("key");
        const auto row = [](const char *raw, const char *display, const char *sort, const char *key) {
            QTest::newRow(raw) << QString::fromUtf8(raw) << QString::fromUtf8(display) << QString::fromUtf8(sort)
                               << QString::fromUtf8(key);
        };
        row("Isaac Asimov", "Isaac Asimov", "Asimov, Isaac", "isaac asimov");
        row("Asimov, Isaac", "Isaac Asimov", "Asimov, Isaac", "isaac asimov");
        row("Asimov_ Isaac", "Isaac Asimov", "Asimov, Isaac", "isaac asimov");
        row("A.B.C. Ferrán", "A.B.C. Ferrán", "Ferrán, A.B.C.", "abc ferran");
        row("A. B. C. Ferrán", "A. B. C. Ferrán", "Ferrán, A. B. C.", "abc ferran");
        row("Ferrán, A.B.C", "A.B.C Ferrán", "Ferrán, A.B.C", "abc ferran");
        row("AB Ferrán", "AB Ferrán", "Ferrán, AB", "ab ferran");
        row("Ferrán, Julio, Sir, 1871-1932", "Julio Ferrán", "Ferrán, Julio", "julio ferran");
        row("Ferrán, A. B. (Ana Beatriz)", "A. B. Ferrán", "Ferrán, A. B.", "ab ferran");
        row("Zenobia", "Zenobia", "Zenobia", "zenobia");
    }

    void authorNames()
    {
        QFETCH(QString, raw);
        QFETCH(QString, display);
        QFETCH(QString, sort);
        QFETCH(QString, key);
        const AuthorName name = parseAuthor(raw);
        QCOMPARE(name.display, display);
        QCOMPARE(name.sort, sort);
        QCOMPARE(name.key, key);
    }

    void fileAsDecidesTheSurname()
    {
        QCOMPARE(parseAuthor(QStringLiteral("Gabriel García Márquez"), QStringLiteral("García Márquez, Gabriel")).sort,
            QStringLiteral("García Márquez, Gabriel"));
        // Si el «file-as» es de otra persona, no se usa.
        QCOMPARE(parseAuthor(QStringLiteral("Ana Pérez"), QStringLiteral("Asimov, Isaac")).sort,
            QStringLiteral("Pérez, Ana"));
    }

    void authorsAreSplitOnlyWhenClear()
    {
        QCOMPARE(splitAuthors(QStringLiteral("Ana Uno & B. C. Dos; Eva D. Tres")),
            (QStringList { QStringLiteral("Ana Uno"), QStringLiteral("B. C. Dos"), QStringLiteral("Eva D. Tres") }));
        QCOMPARE(splitAuthors(QStringLiteral("Ana y Luis Ferrán")).size(), 1);
    }

    void invertedNames()
    {
        QVERIFY(looksInverted(QStringLiteral("Asimov, Isaac")));
        QVERIFY(looksInverted(QStringLiteral("Ferrán_ Julio")));
        QVERIFY(!looksInverted(QStringLiteral("Sombra del faro, La")));
        QVERIFY(!looksInverted(QStringLiteral("Isaac Asimov")));
    }

    void fileNames_data()
    {
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("author");
        QTest::addColumn<QString>("series");
        const auto row = [](const char *path, const char *title, const char *author, const char *series = "") {
            QTest::newRow(path) << QString::fromUtf8(path) << QString::fromUtf8(title) << QString::fromUtf8(author)
                                << QString::fromUtf8(series);
        };
        // Las formas que se ven en la práctica, con nombres inventados.
        row("Julio Ferrán/Niebla Azul (2050)/Niebla Azul - Julio Ferrán.epub", "Niebla Azul", "Julio Ferrán");
        row("F/Ferrán_ Julio/Faros A Oscuras (5005)/Faros A Oscuras - Ferrán_ Julio.epub", "Faros A Oscuras",
            "Ferrán, Julio");
        row("F/Ferrán, Julio - Sombra del faro, La.pdf", "La Sombra del faro", "Ferrán, Julio");
        row("N/Nadal, Eva - El enigma del reloj.pdf", "El enigma del reloj", "Nadal, Eva");
        row("Zoe Conocida - Los faroleros - v1.0.pdf", "Los faroleros", "Zoe Conocida");
        row("Vida de una farera (Eva Nadal) (z-lib.org).epub", "Vida de una farera", "Eva Nadal");
        row("Quidam - [La saga del faro 01] Volumen A [12345] (r1.3).epub", "Volumen A", "Quidam",
            "La saga del faro");
        row("Varios/Ferrán, Julio - Una niebla amarga- Julio Ferrán.epub", "Una niebla amarga", "Ferrán, Julio");
        row("Ferrán, Julio, Sir/Faros/1234.epub", "Faros", "Ferrán, Julio, Sir");
        row("Ferrán, Julio, Sir/Faros/1984.epub", "1984", "Ferrán, Julio, Sir");
        row("faro-rojo.epub", "faro-rojo", "");
    }

    void fileNames()
    {
        QFETCH(QString, path);
        QFETCH(QString, title);
        QFETCH(QString, author);
        QFETCH(QString, series);
        const auto known = [](const QString &key) {
            return key == QLatin1String("zoe conocida") || key == QLatin1String("quidam");
        };
        const NameGuess guess = guessFromPath(path, known);
        QCOMPARE(guess.title, title);
        QCOMPARE(guess.author, author);
        QCOMPARE(guess.series, series);
    }

    void isbn()
    {
        QCOMPARE(normalizeIsbn(QStringLiteral("978-0-306-40615-7")), QStringLiteral("9780306406157"));
        QCOMPARE(normalizeIsbn(QStringLiteral("urn:isbn:0-306-40615-2")), QStringLiteral("9780306406157"));
        QCOMPARE(normalizeIsbn(QStringLiteral("080442957X")), QStringLiteral("9780804429573"));
        QCOMPARE(normalizeIsbn(QStringLiteral("9780306406158")), QString()); // dígito de control
        QCOMPARE(normalizeIsbn(QStringLiteral("f3a1c2d4-1234-5678")), QString());
        for (const char *text : { "ISBN 13 978 0 306 40615 7", "ISBN-13: 978-0-306-40615-7", "ISBN13 9780306406157", "ISBN9780306406157",
                 "ISBN-10 0-306-40615-2", "ISBN 0 306 40615 2 (rústica)", "0306406152 9780306406157", "9780804429573x 978-0-306-40615-7",
                 "978\xe2\x80\x90" "0\xe2\x80\x90" "306\xe2\x80\x90" "40615\xe2\x80\x90" "7" })
            QCOMPARE(normalizeIsbn(QString::fromUtf8(text)), QStringLiteral("9780306406157"));
        // Los identificadores al azar no son ISBN, por muchas cifras que tengan.
        for (const char *text : { "urn:uuid:0306406152ab-4123-8123-812345678901", "5f0306406152", "a9780306406157", "9780306406157b",
                 "97803064061570", "0000000000", "X306406152", "03064X6152" })
            QCOMPARE(normalizeIsbn(QString::fromUtf8(text)), QString());
        QVERIFY(normalizeIsbn(QString(200000, QLatin1Char('1'))).isEmpty());
    }

    void language()
    {
        QCOMPARE(normalizeLanguage(QStringLiteral("es-ES")), QStringLiteral("es"));
        QCOMPARE(normalizeLanguage(QStringLiteral("SPA")), QStringLiteral("es"));
        QCOMPARE(normalizeLanguage(QStringLiteral("Español")), QStringLiteral("es"));
        QCOMPARE(normalizeLanguage(QStringLiteral("und")), QString());
    }

    void date()
    {
        // Con hora y zona, el día es el de aquí: es como lo enseña quien lo escribió (Calibre).
        for (const char *text : { "2010-05-31T22:00:00+00:00", "2009-12-31 23:00:00+00:00", "2010-01-01T04:30:00Z", "2010-06-30T20:00:00.123+0200" }) {
            QString iso = QString::fromLatin1(text).replace(QLatin1Char(' '), QLatin1Char('T')).replace(QStringLiteral(".123+0200"), QStringLiteral("+02:00"));
            QCOMPARE(normalizeDate(QString::fromLatin1(text)), QDateTime::fromString(iso, Qt::ISODate).toLocalTime().date().toString(Qt::ISODate));
        }
        QCOMPARE(normalizeDate(QStringLiteral("2001-05-03T00:00:00+00:00")), QStringLiteral("2001-05-03"));
        QCOMPARE(normalizeDate(QStringLiteral("20010503")), QStringLiteral("2001-05-03"));
        for (const char *text : { "12051998", "12345", "2000000000008", "20011399" })
            QCOMPARE(normalizeDate(QString::fromLatin1(text)), QString());
        QCOMPARE(normalizeDate(QStringLiteral("1605")), QStringLiteral("1605"));
        QCOMPARE(normalizeDate(QStringLiteral("2010-13-01")), QStringLiteral("2010"));
        QCOMPARE(normalizeDate(QStringLiteral("0101-01-01T00:00:00+00:00")), QString());
        QCOMPARE(normalizeDate(QStringLiteral("hace mucho")), QString());
    }

    void xxh64MatchesTheReference()
    {
        // Valores de la implementación de referencia de xxHash.
        QCOMPARE(xxh64("", 0), Q_UINT64_C(0xEF46DB3751D8E999));
        QCOMPARE(xxh64("a", 1), Q_UINT64_C(0xD24EC4F1A98C6E5B));
        QCOMPARE(xxh64("abc", 3), Q_UINT64_C(0x44BC2CF5AD770999));
        const QByteArray fox = "Nobody inspects the spammish repetition";
        QCOMPARE(xxh64(fox.constData(), size_t(fox.size())), Q_UINT64_C(0xFBCEA83C8A378BF1));
    }

    void hashesSeeSizeAndBothEnds()
    {
        const auto quick = [](QByteArray data) {
            QBuffer buffer(&data);
            buffer.open(QIODevice::ReadOnly);
            return quickHash(buffer);
        };
        const auto full = [](QByteArray data) {
            QBuffer buffer(&data);
            buffer.open(QIODevice::ReadOnly);
            return fullHash(buffer);
        };
        const QByteArray base(400 * 1024, 'x');
        QByteArray head = base;
        head[10] = 'y';
        QByteArray tail = base;
        tail[tail.size() - 10] = 'y';
        QByteArray middle = base;
        middle[200 * 1024] = 'y';
        QVERIFY(quick(base) != quick(head));
        QVERIFY(quick(base) != quick(tail));
        QVERIFY(quick(base) != quick(base + 'x'));
        QCOMPARE(quick(base), quick(middle)); // por eso existe la completa
        QVERIFY(full(base) != full(middle));
        QCOMPARE(full(base).value(), xxh64(base.constData(), size_t(base.size())));
        QVERIFY(quick(QByteArray()).has_value());
    }
};

QTEST_GUILESS_MAIN(TestText)
#include "tst_text.moc"
