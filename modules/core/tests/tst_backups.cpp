// Las copias de seguridad: que se hacen, que sirven y que no se pierde nada por el camino.

#include "libros/Backups.hpp"
#include "libros/Errors.hpp"
#include "libros/Migrations.hpp"
#include "libros/Store.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <zlib.h>

using namespace libros;

namespace {

struct Fixture {
    QTemporaryDir dir;
    QString path = dir.filePath(QStringLiteral("ñandú/catalogo.sqlite"));
    std::unique_ptr<Store> store = Store::open(path);
    Backups backups { path };

    void add(const QString &name)
    {
        QDir().mkpath(dir.filePath(name));
        store->addCollection(name, dir.filePath(name));
    }
    QStringList collections()
    {
        QStringList names;
        for (const Collection &c : store->collections())
            names << c.name;
        return names;
    }
    void close() { store.reset(); }
    void reopen() { store = Store::open(path); }
};

QDateTime at(int days, int hours = 0) { return QDateTime(QDate(2030, 1, 7), QTime(10, 0), QTimeZone::utc()).addDays(days).addSecs(hours * 3600); }

template <typename F>
bool fails(F f)
{
    try {
        f();
    } catch (const Error &) {
        return true;
    }
    return false;
}

QByteArray contents(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QByteArray gzip(const QByteArray &data)
{
    z_stream s {};
    deflateInit2(&s, 1, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY);
    QByteArray out(qsizetype(deflateBound(&s, uLong(data.size()))) + 64, '\0');
    QByteArray in = data;
    s.next_in = reinterpret_cast<Bytef *>(in.data());
    s.avail_in = uInt(in.size());
    s.next_out = reinterpret_cast<Bytef *>(out.data());
    s.avail_out = uInt(out.size());
    deflate(&s, Z_FINISH);
    out.resize(qsizetype(s.total_out));
    deflateEnd(&s);
    return out;
}

} // namespace

class TestBackups : public QObject {
    Q_OBJECT

private slots:
    void roundTrip()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        QVERIFY(QFile::exists(backup));
        QCOMPARE(QDir(f.backups.folder()).entryList(QDir::Files).size(), 1); // sin restos
        f.add(QStringLiteral("Dos"));
        f.close();

        const QString aside = f.backups.restore(backup);
        f.reopen();
        QCOMPARE(f.collections(), QStringList { QStringLiteral("Uno") });
        QVERIFY(f.store->integrityProblems().isEmpty());
        f.close();

        // El de antes está apartado, entero: se puede volver a él.
        QVERIFY(QFile::exists(aside));
        auto old = Store::open(aside);
        QCOMPARE(old->collections().size(), 2);
    }

    // Lo último que se hizo puede estar solo en el diario.
    void whatIsInTheJournalIsCopied()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        QVERIFY(QFile::exists(f.path + QStringLiteral("-wal")));
        const QString backup = f.backups.make(*f.store, at(0));
        f.close();
        QFile::remove(f.path);
        QCOMPARE(f.backups.restore(backup), QString()); // no había nada que apartar
        f.reopen();
        QCOMPARE(f.collections(), QStringList { QStringLiteral("Uno") });
    }

    void aDamagedCatalogCanBeRecovered()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.close();
        QFile file(f.path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QByteArray(5000, 'z'));
        file.close();
        f.backups.restore(backup);
        f.reopen();
        QCOMPARE(f.collections(), QStringList { QStringLiteral("Uno") });
    }

    void aDamagedBackupIsRejected()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.add(QStringLiteral("Dos"));
        f.close();
        const QByteArray good = contents(backup);
        const QByteArray before = contents(f.path);
        const auto attempt = [&](const QByteArray &data) {
            QFile file(backup);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
                return false;
            file.write(data);
            file.close();
            return fails([&] { f.backups.restore(backup); });
        };
        QVERIFY(attempt(QByteArray()));
        QVERIFY(attempt("basura"));
        QVERIFY(attempt(good.left(good.size() / 2)));
        QVERIFY(attempt(good.left(good.size() - 1)));
        QByteArray flipped = good;
        flipped[flipped.size() / 2] = char(flipped[flipped.size() / 2] ^ 0x10);
        QVERIFY(attempt(flipped));
        // Ni el catálogo ni la carpeta han cambiado.
        QCOMPARE(contents(f.path), before);
        QVERIFY(!QFile::exists(f.path + QStringLiteral(".antes-de-recuperar")));
        QVERIFY(!QFile::exists(f.path + QStringLiteral(".recuperado.parcial")));
        QVERIFY(!attempt(good));
    }

    // Bien comprimida, pero lo de dentro no es un catálogo, o está estropeado.
    void whatIsInsideIsChecked()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.close();
        const QByteArray before = contents(f.path);
        const auto attempt = [&](const QByteArray &inside) {
            QFile file(backup);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
                return false;
            file.write(gzip(inside));
            file.close();
            return fails([&] { f.backups.restore(backup); });
        };
        QVERIFY(attempt("hola"));
        QVERIFY(attempt(QByteArray()));
        QByteArray damaged = before;
        for (qsizetype i = 4096; i < damaged.size(); ++i)
            damaged[i] = char(damaged[i] ^ 0x5A);
        QVERIFY(attempt(damaged));
        QByteArray foreign = before;
        foreign[68] = 'X'; // la marca que dice que es un catálogo de Libros
        QVERIFY(attempt(foreign));
        QCOMPARE(contents(f.path), before);
        QVERIFY(!attempt(before));
    }

    void anOpenCatalogIsNotReplaced()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.add(QStringLiteral("Dos"));
        QVERIFY(fails([&] { f.backups.restore(backup); }));
        QCOMPARE(f.collections().size(), 2);
        f.add(QStringLiteral("Tres")); // y sigue funcionando
        QCOMPARE(f.collections().size(), 3);
    }

    // Una copia de una versión más moderna no se puede poner en el lugar del catálogo.
    void aNewerBackupIsRejected()
    {
        Fixture f;
        QList<Migration> newer = builtInMigrations();
        newer.append({ newer.last().version + 1, QStringLiteral("futuro"), { QStringLiteral("CREATE TABLE futuro (a TEXT) STRICT") } });
        const QString other = f.dir.filePath(QStringLiteral("otro/catalogo.sqlite"));
        auto future = Store::open(other, newer);
        const QString backup = Backups(other).make(*future, at(0));
        QVERIFY(!backup.isEmpty());
        f.add(QStringLiteral("Uno"));
        f.close();
        QVERIFY(fails([&] { f.backups.restore(backup); }));
        f.reopen();
        QCOMPARE(f.collections(), QStringList { QStringLiteral("Uno") });
    }

    void dueOnceADayAndOnlyIfChanged()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QDateTime now = QDateTime::currentDateTimeUtc();
        QVERIFY(f.backups.isDue(now));
        f.backups.make(*f.store, now.addDays(-3));
        QVERIFY(f.backups.isDue(now));                // ha cambiado después (hoy)
        QVERIFY(!f.backups.isDue(now.addDays(-3).addSecs(3600))); // hace una hora de la última
        f.backups.make(*f.store, now.addSecs(60));
        f.close();
        QVERIFY(!f.backups.isDue(now));
        QVERIFY(!f.backups.isDue(now.addDays(5)));    // no ha cambiado
        // El reloj estuvo adelantado: no se queda sin copias para siempre.
        QVERIFY(f.backups.isDue(now.addDays(-400)));
    }

    void rotation()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        QDir().mkpath(f.backups.folder());
        QFile own(f.backups.folder() + QStringLiteral("/nota.txt"));
        QVERIFY(own.open(QIODevice::WriteOnly));
        own.write("hola");
        own.close();
        QFile similar(f.backups.folder() + QStringLiteral("/catalogo-vacaciones.sqlite.gz"));
        QVERIFY(similar.open(QIODevice::WriteOnly));
        similar.close();
        // Del lunes 7 de enero de 2030, sesenta días, uno detrás de otro.
        for (int d = 0; d < 60; ++d) {
            QVERIFY(!f.backups.make(*f.store, at(d)).isEmpty());
            QVERIFY(f.backups.list().size() <= 3 + 4);
        }
        QList<int> kept;
        for (const Backup &b : f.backups.list())
            kept << int(at(0).daysTo(b.when));
        // Las tres últimas, y los domingos de las tres semanas anteriores.
        QCOMPARE(kept, (QList<int> { 59, 58, 57, 55, 48, 41 }));
        QVERIFY(own.exists() && similar.exists());
    }

    void aFailedCopyRemovesNothing()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        for (int d = 0; d < 5; ++d)
            f.backups.make(*f.store, at(d));
        const qsizetype before = f.backups.list().size();
        // Donde iría la copia hay una carpeta: no se puede escribir.
        QDir().mkpath(f.backups.folder() + QStringLiteral("/catalogo-20300201-100000.sqlite.parcial.parcial/x"));
        QVERIFY(fails([&] { f.backups.make(*f.store, QDateTime(QDate(2030, 2, 1), QTime(10, 0), QTimeZone::utc())); }));
        QCOMPARE(f.backups.list().size(), before);
    }

    void cancelling()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const std::atomic<bool> cancel { true };
        QVERIFY(f.backups.make(*f.store, at(0), &cancel).isEmpty());
        QVERIFY(QDir(f.backups.folder()).entryList(QDir::Files).isEmpty());
    }

    void leftoversAreCleaned()
    {
        Fixture f;
        QDir().mkpath(f.backups.folder());
        QFile left(f.backups.folder() + QStringLiteral("/catalogo-20290101-000000.sqlite.gz.parcial"));
        QVERIFY(left.open(QIODevice::WriteOnly));
        left.close();
        f.backups.make(*f.store, at(0));
        QCOMPARE(QDir(f.backups.folder()).entryList(QDir::Files).size(), 1);
    }
};

QTEST_GUILESS_MAIN(TestBackups)
#include "tst_backups.moc"
