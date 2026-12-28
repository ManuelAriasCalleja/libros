// Reconocer los eReaders por sus carpetas, y los nombres con los que se copian los libros.

#include "libros/Devices.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace libros;

class TestDevices : public QObject {
    Q_OBJECT

private slots:
    void identifies_data()
    {
        QTest::addColumn<QStringList>("folders");
        QTest::addColumn<QString>("label");
        QTest::addColumn<bool>("removable");
        QTest::addColumn<bool>("found");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("folder");
        const auto row = [](const char *tag, const QStringList &folders, const QString &label, bool removable,
                             DeviceKind kind, const QString &name, const QString &folder) {
            QTest::newRow(tag) << folders << label << removable << true << int(kind) << name << folder;
        };
        const auto none = [](const char *tag, const QStringList &folders, const QString &label) {
            QTest::newRow(tag) << folders << label << false << false << 0 << QString() << QString();
        };
        row("kindle", { "documents", "system/thumbnails" }, "Kindle", true, DeviceKind::Kindle, "Kindle", "documents");
        row("kindle con otro nombre", { "documents", "system/thumbnails" }, "MI LECTOR", false, DeviceKind::Kindle,
            "Kindle", "documents");
        row("kobo", { ".kobo" }, "KOBOeReader", true, DeviceKind::Kobo, "Kobo", "Libros");
        row("tolino", { ".tolino", "Books" }, "tolino", true, DeviceKind::Tolino, "Tolino", "Books");
        row("tolino con carpetas de kobo", { ".kobo" }, "tolino", true, DeviceKind::Tolino, "Tolino", "Libros");
        row("pocketbook", { "applications", "system/config" }, "PB740", true, DeviceKind::PocketBook, "PocketBook",
            "Libros");
        row("nook", { "NOOK/My Files/Books" }, "NOOK", true, DeviceKind::Nook, "Nook", "NOOK/My Files/Books");
        row("desconocido", { "eBooks" }, "LECTOR", true, DeviceKind::Other, "LECTOR", "eBooks");
        // El nombre de la marca, dentro de otra palabra, no dice nada.
        none("bartolino", { "eBooks" }, "BARTOLINO");
        none("chinook", { "eBooks" }, "Chinook");
        row("mynook", {}, "myNOOK", true, DeviceKind::Nook, "Nook", "Libros");
        // Un disco externo no es un eReader, aunque tenga una carpeta de documentos.
        none("disco externo", { "documents", "Books" }, "Copias");
    }

    void identifies()
    {
        QFETCH(QStringList, folders);
        QFETCH(QString, label);
        QFETCH(bool, removable);
        QFETCH(bool, found);
        QTemporaryDir dir;
        for (const QString &folder : folders)
            QVERIFY(QDir(dir.path()).mkpath(folder));
        const std::optional<Device> device = identifyDevice({ dir.path(), label, removable, false, 1234 });
        QCOMPARE(device.has_value(), found);
        if (!found)
            return;
        QTEST(int(device->kind), "kind");
        QTEST(device->name, "name");
        QCOMPARE(device->root, dir.path());
        QCOMPARE(device->freeBytes, qint64(1234));
        QFETCH(QString, folder);
        // «Books» y «books» son la misma en un disco que no distingue mayúsculas.
        QCOMPARE(device->folder.toLower(), folder.toLower());
    }

    void aVolumeWithoutNameStillHasOne()
    {
        QTemporaryDir dir;
        const std::optional<Device> device = identifyDevice({ dir.path(), {}, true });
        QVERIFY(device);
        QVERIFY(!device->name.isEmpty());
    }

    void aVolumeThatIsGone()
    {
        QTemporaryDir dir;
        QVERIFY(!identifyDevice({ dir.filePath(QStringLiteral("no está")), QStringLiteral("Kindle"), true }));
    }

    // El disco del sistema no se ofrece nunca, y preguntar no falla en ningún ordenador.
    void theSystemDiskIsNotOffered()
    {
        const QList<Volume> volumes = mountedVolumes();
        for (const Volume &v : volumes) {
            QVERIFY(!v.root.isEmpty());
            QVERIFY(v.root != QDir::rootPath());
        }
    }

    void formats()
    {
        QVERIFY(!deviceFormats(DeviceKind::Kindle).contains(QStringLiteral("epub")));
        QCOMPARE(deviceFormats(DeviceKind::Kindle).first(), QStringLiteral("azw3"));
        for (const DeviceKind kind : { DeviceKind::Kobo, DeviceKind::Tolino, DeviceKind::Nook, DeviceKind::PocketBook,
                 DeviceKind::Other }) {
            QCOMPARE(deviceFormats(kind).first(), QStringLiteral("epub"));
            QVERIFY(!deviceFormats(kind).contains(QStringLiteral("zip")));
        }
    }

    void fileNames_data()
    {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("authors");
        QTest::addColumn<QString>("expected");
        const auto row = [](const char *tag, const char *title, const char *authors, const char *expected) {
            QTest::newRow(tag) << QString::fromUtf8(title) << QString::fromUtf8(authors) << QString::fromUtf8(expected);
        };
        row("normal", "El faro", "Julio Ferrán", "El faro - Julio Ferrán");
        row("sin autor", "El faro", "", "El faro");
        row("signos", "¿Qué? 1/2: \"A\\B\" <c>|*", "Eva Nadal", "¿Qué 1 2 A B c - Eva Nadal");
        row("oculto", "...y el faro", "", "y el faro");
        row("punto al final", "El faro", "Nadal, E.", "El faro - Nadal, E");
        row("salto de línea", "El\nfaro\t", "", "El faro");
        row("vacío", "", "", "Libro");
        row("solo signos", "???", "", "Libro");
        row("reservado", "Con", "", "Libro Con");
        row("reservado con número", "COM1", "", "Libro COM1");
        row("reservado con punto", "Aux. Manual", "", "Libro Aux. Manual");
        row("reservado con número pequeño", "COM¹", "", "Libro COM¹");
        row("reservado con dólar", "CONIN$", "", "Libro CONIN$");
        row("parecido a uno reservado", "Coma", "", "Coma");
        row("parecido a uno reservado, con punto", "Auxilio. Manual", "", "Auxilio. Manual");
        row("tilde aparte", "Ferra\xCC\x81n", "", "Ferrán");
    }

    void fileNames()
    {
        QFETCH(QString, title);
        QFETCH(QString, authors);
        QTEST(deviceFileName(title, authors), "expected");
    }

    void longFileNames()
    {
        const QString faro = QString::fromUtf8("\xF0\x9F\x97\xBC"); // ocupa dos QChar y cuatro bytes
        const QString name = deviceFileName(faro.repeated(200), QStringLiteral("Eva Nadal"));
        QVERIFY(name.toUtf8().size() <= 180);
        QVERIFY(name.size() > 80);
        QCOMPARE(name, faro.repeated(name.size() / 2)); // ninguno partido
        QTemporaryDir dir;
        QFile file(dir.filePath(name + QStringLiteral(" (99).kepub.epub.AbCdEf")));
        QVERIFY(file.open(QIODevice::WriteOnly));
    }
};

QTEST_GUILESS_MAIN(TestDevices)
#include "tst_devices.moc"
