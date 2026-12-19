// La línea de órdenes, de principio a fin: se ejecuta el programa y se mira qué dice y qué devuelve.

#include "EpubBuilder.hpp"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#ifdef Q_OS_UNIX
#include <csignal>
#endif

using namespace libros::test;

namespace {

struct Output {
    int code = -1;
    QString out;
    QString err;
};

struct Fixture {
    QTemporaryDir dir;

    Fixture() { QDir(dir.path()).mkpath(QStringLiteral("libros")); }

    QString path(const QString &name) const { return dir.filePath(name); }
    QString catalog() const { return path(QStringLiteral("datos/c.sqlite")); }

    void write(const QString &name, const QByteArray &data) const
    {
        QFile file(path(QStringLiteral("libros/") + name));
        QDir().mkpath(QFileInfo(file.fileName()).absolutePath());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(data);
    }

    Output run(QStringList args) const
    {
        args.prepend(QStringLiteral("--catalogo=") + catalog());
        QProcess process;
        process.start(qEnvironmentVariable("LIBROS_CLI"), args);
        Output o;
        if (!process.waitForFinished(60000))
            return o;
        o.code = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -2;
        o.out = QString::fromUtf8(process.readAllStandardOutput());
        o.err = QString::fromUtf8(process.readAllStandardError());
        return o;
    }

    // Una colección con un libro.
    void start() const
    {
        write(QStringLiteral("faro.epub"), simpleEpub(QStringLiteral("El faro %1 de \x1B[31mEva"), QStringLiteral("Julio Ferrán")));
        const Output o = run({ QStringLiteral("coleccion"), QStringLiteral("anadir"), path(QStringLiteral("libros")), QStringLiteral("Mía %2") });
        QVERIFY2(o.code == 0, qPrintable(o.out + o.err));
    }
};

} // namespace

class TestCli : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY2(QFileInfo(qEnvironmentVariable("LIBROS_CLI")).isExecutable(), "Falta LIBROS_CLI: se ejecuta con ctest.");
    }

    void everyCommand()
    {
        Fixture f;
        f.start();
        QVERIFY(f.run({ QStringLiteral("coleccion"), QStringLiteral("listar") }).out.contains(QStringLiteral("Mía %2")));
        const Output found = f.run({ QStringLiteral("buscar"), QStringLiteral("faro") });
        QCOMPARE(found.code, 0);
        QVERIFY2(found.out.contains(QStringLiteral("El faro %1 de")) && found.out.contains(QStringLiteral("Julio Ferrán")), qPrintable(found.out));
        QVERIFY(!found.out.contains(QChar(0x1B)));
        const Output book = f.run({ QStringLiteral("ficha"), QStringLiteral("1") });
        QCOMPARE(book.code, 0);
        QVERIFY(book.out.contains(QStringLiteral("Mía %2: faro.epub")));
        QCOMPARE(f.run({ QStringLiteral("escanear") }).code, 0);
        QCOMPARE(f.run({ QStringLiteral("escanear"), QStringLiteral("1") }).code, 0);
        QCOMPARE(f.run({ QStringLiteral("incidencias") }).code, 0);
        QCOMPARE(f.run({ QStringLiteral("incidencias"), QStringLiteral("1") }).code, 0);
        QCOMPARE(f.run({ QStringLiteral("duplicados") }).code, 0);
        QVERIFY(f.run({ QStringLiteral("estado") }).out.startsWith(QStringLiteral("1 libros")));
        QCOMPARE(f.run({ QStringLiteral("comprobar") }).code, 0);
        QCOMPARE(f.run({ QStringLiteral("exportar"), f.path(QStringLiteral("x.csv")) }).code, 0);
        QVERIFY(QFileInfo(f.path(QStringLiteral("x.csv"))).size() > 50);
        QCOMPARE(f.run({ QStringLiteral("exportar"), f.path(QStringLiteral("x.json")), QStringLiteral("faro") }).code, 0);
        QVERIFY(f.run({ QStringLiteral("exportar"), f.path(QStringLiteral("libros/x.csv")) }).code != 0);
        const Output backup = f.run({ QStringLiteral("copias"), QStringLiteral("hacer") });
        QCOMPARE(backup.code, 0);
        QVERIFY(f.run({ QStringLiteral("copias") }).out.contains(QStringLiteral("1 copias")));
        QCOMPARE(f.run({ QStringLiteral("coleccion"), QStringLiteral("quitar"), QStringLiteral("1") }).code, 0);
        QVERIFY(f.run({ QStringLiteral("estado") }).out.startsWith(QStringLiteral("0 libros")));
        const Output restored = f.run({ QStringLiteral("copias"), QStringLiteral("recuperar"), backup.out.trimmed() });
        QVERIFY2(restored.code == 0, qPrintable(restored.err));
        QVERIFY(f.run({ QStringLiteral("estado") }).out.startsWith(QStringLiteral("1 libros")));
        // Cambiar la carpeta de una colección.
        QVERIFY(QDir(f.dir.path()).rename(QStringLiteral("libros"), QStringLiteral("otra")));
        QCOMPARE(f.run({ QStringLiteral("escanear") }).code, 2);
        QCOMPARE(f.run({ QStringLiteral("coleccion"), QStringLiteral("mover"), QStringLiteral("1"), f.path(QStringLiteral("otra")) }).code, 0);
        QCOMPARE(f.run({ QStringLiteral("escanear") }).code, 0);
    }

    // Lo que no se entiende no hace nada: ni siquiera un catálogo vacío en un sitio equivocado.
    void mistakes_data()
    {
        QTest::addColumn<QString>("line");
        for (const char *line : { "", "busca faro", "coleccion", "coleccion anadir", "coleccion borrar 1", "coleccion quitar",
                 "coleccion quitar 1 2", "coleccion listar 1", "escanear 1 2", "ficha", "ficha 1 2", "incidencias 1 2", "estado 1",
                 "duplicados 1", "comprobar 1", "exportar", "copias borrar", "copias hacer 1", "copias recuperar",
                 "buscar faro --limite=abc", "buscar faro --limite=-1", "buscar faro --orden=color", "--inventada", "estado",
                 "buscar faro", "escanear", "coleccion listar", "copias hacer" })
            QTest::newRow(*line ? line : "nada") << QString::fromLatin1(line);
    }

    void mistakes()
    {
        QFETCH(QString, line);
        Fixture f;
        const Output o = f.run(line.split(QLatin1Char(' '), Qt::SkipEmptyParts));
        QCOMPARE(o.code, 1);
        QVERIFY(!o.err.isEmpty());
        QVERIFY(!QFileInfo::exists(f.catalog()));
    }

    void whatIsNotThere()
    {
        Fixture f;
        f.start();
        QCOMPARE(f.run({ QStringLiteral("incidencias"), QStringLiteral("99") }).code, 1);
        QCOMPARE(f.run({ QStringLiteral("escanear"), QStringLiteral("99") }).code, 1);
        QCOMPARE(f.run({ QStringLiteral("ficha"), QStringLiteral("99") }).code, 1);
        QCOMPARE(f.run({ QStringLiteral("ficha"), QStringLiteral("uno") }).code, 1);
        QCOMPARE(f.run({ QStringLiteral("coleccion"), QStringLiteral("quitar"), QStringLiteral("99") }).code, 1);
        QCOMPARE(f.run({ QStringLiteral("copias"), QStringLiteral("recuperar"), f.path(QStringLiteral("no.sqlite")) }).code, 1);
    }

    // Un fichero que no es un catálogo se dice, y se queda como estaba.
    void notACatalog()
    {
        Fixture f;
        QDir(f.dir.path()).mkpath(QStringLiteral("datos"));
        QFile file(f.catalog());
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QByteArray("esto no es una base de datos\n").repeated(100));
        file.close();
        const Output o = f.run({ QStringLiteral("estado") });
        QCOMPARE(o.code, 1);
        QVERIFY(!o.err.isEmpty());
        QCOMPARE(QFileInfo(f.catalog()).size(), 2900);
    }

#ifdef Q_OS_LINUX
    // Con el disco lleno no se puede decir que ha ido bien.
    void outputThatDoesNotFit()
    {
        Fixture f;
        f.start();
        QProcess process;
        process.setStandardOutputFile(QStringLiteral("/dev/full"));
        process.start(qEnvironmentVariable("LIBROS_CLI"), { QStringLiteral("--catalogo=") + f.catalog(), QStringLiteral("estado") });
        QVERIFY(process.waitForFinished());
        QCOMPARE(process.exitCode(), 1);
    }
#endif

#ifdef Q_OS_UNIX
    // Interrumpir un escaneo guarda lo leído, y se nota en lo que devuelve.
    void interruptedScan()
    {
        Fixture f;
        f.start();
        for (int i = 0; i < 4000; ++i)
            f.write(QStringLiteral("%1.epub").arg(i), simpleEpub(QStringLiteral("Libro %1").arg(i), QStringLiteral("Eva Nadal")));
        QProcess process;
        process.start(qEnvironmentVariable("LIBROS_CLI"), { QStringLiteral("--catalogo=") + f.catalog(), QStringLiteral("escanear") });
        QVERIFY(process.waitForStarted());
        QVERIFY(process.waitForReadyRead()); // el nombre de la colección
        ::kill(pid_t(process.processId()), SIGINT);
        QVERIFY(process.waitForFinished());
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 3);
        QCOMPARE(f.run({ QStringLiteral("escanear") }).code, 0);
        QVERIFY(f.run({ QStringLiteral("estado") }).out.startsWith(QStringLiteral("4001 libros")));
        QCOMPARE(f.run({ QStringLiteral("comprobar") }).code, 0);
    }
#endif
};

QTEST_GUILESS_MAIN(TestCli)
#include "tst_cli.moc"
