// Las copias de seguridad: que se hacen, que sirven y que no se pierde nada por el camino.

#include "TimeLimit.hpp"
#include "libros/Backups.hpp"
#include "libros/Errors.hpp"
#include "libros/Migrations.hpp"
#include "libros/Store.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLockFile>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <atomic>
#include <chrono>
#include <thread>
#include <zlib.h>

#ifdef Q_OS_LINUX
#include <csignal>
#include <sys/resource.h>
#endif

using namespace libros;
using namespace libros::test;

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

    // Probar una copia y luego otra es lo natural: lo que se aparta la primera vez no se pierde, y se
    // puede volver a ello.
    void restoringTwiceLosesNothing()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.add(QStringLiteral("Dos"));
        f.close();
        const QString first = f.backups.restore(backup);
        const QString second = f.backups.restore(backup);
        QVERIFY(first != second && QFile::exists(first) && QFile::exists(second));
        // Salen en la lista, señalados, y no cuentan como copias que rotar.
        int aside = 0;
        for (const Backup &b : f.backups.list())
            aside += b.aside ? 1 : 0;
        QCOMPARE(aside, 2);
        f.backups.restore(first);
        f.reopen();
        QCOMPARE(f.collections(), (QStringList { QStringLiteral("Dos"), QStringLiteral("Uno") }));
        for (int d = 1; d < 20; ++d)
            f.backups.make(*f.store, at(d));
        QVERIFY(QFile::exists(first) && QFile::exists(second));
    }

    // Con el reloj atrasado, todas las copias parecen del futuro: la que se acaba de hacer no se borra, ni
    // las de antes.
    void clockBehind()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        for (int d = 0; d < 40; ++d)
            f.backups.make(*f.store, at(d));
        const qsizetype before = f.backups.list().size();
        const QDateTime old(QDate(2015, 1, 1), QTime(0, 0), QTimeZone::utc());
        QVERIFY(f.backups.isDue(old));
        const QString made = f.backups.make(*f.store, old);
        QVERIFY(!made.isEmpty() && QFile::exists(made));
        QCOMPARE(f.backups.list().size(), before + 1);
        QVERIFY(!f.backups.isDue(old.addSecs(3600))); // ya está hecha la de hoy
        for (int d = 1; d < 30; ++d)
            QVERIFY(QFile::exists(f.backups.make(*f.store, old.addDays(d))));
        QVERIFY(f.backups.list().size() <= before + 7);
        // Al arreglar el reloj, las de 2015 son las más viejas.
        const QString now = f.backups.make(*f.store, at(41));
        QVERIFY(QFile::exists(now));
        QVERIFY(f.backups.list().size() <= 7);
    }

    // Un reloj que estuvo adelantado no deja sin copias hasta que llegue esa fecha.
    void clockWasAhead()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        for (int d = 0; d < 40; ++d)
            f.backups.make(*f.store, at(3650 + d));
        for (int d = 0; d < 40; ++d) {
            QVERIFY(f.backups.isDue(at(d, 1)) || d > 0);
            QVERIFY(QFile::exists(f.backups.make(*f.store, at(d))));
            QVERIFY(!f.backups.isDue(at(d, 1)));
        }
    }

#ifdef Q_OS_LINUX
    // Si la copia no cabe, lo que se ha llegado a escribir no se queda ocupando el sitio que falta.
    void aCopyThatDoesNotFitLeavesNothing()
    {
        Fixture f;
        for (int i = 0; i < 200; ++i)
            f.add(QStringLiteral("Una colección con un nombre bastante largo para que ocupe, número %1").arg(i));
        const rlim_t limit = 64 * 1024;
        rlimit before {};
        getrlimit(RLIMIT_FSIZE, &before);
        const rlimit small { limit, before.rlim_max };
        const auto handler = std::signal(SIGXFSZ, SIG_IGN);
        setrlimit(RLIMIT_FSIZE, &small);
        const bool failed = fails([&] { f.backups.make(*f.store, at(0)); });
        f.close();
        QList<Migration> newer = builtInMigrations();
        newer.append({ newer.last().version + 1, QStringLiteral("futuro"), { QStringLiteral("CREATE TABLE futuro (a TEXT) STRICT") } });
        const bool migrationFailed = fails([&] { Store::open(f.path, newer); });
        setrlimit(RLIMIT_FSIZE, &before);
        std::signal(SIGXFSZ, handler);
        QVERIFY(failed && migrationFailed);
        QCOMPARE(QDir(f.backups.folder()).entryList(QDir::Files | QDir::Hidden), QStringList());
        const QStringList left = QFileInfo(f.path).dir().entryList({ QStringLiteral("*.copia-v*") });
        QCOMPARE(left, QStringList());
    }
#endif

    // El diario no se puede quitar (en Windows, lo tiene abierto el antivirus): no se cambia nada.
    void ifTheJournalCannotBeMovedNothingChanges()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.close();
        QFile file(f.path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QByteArray(5000, 'z'));
        file.close();
        QVERIFY(QDir().mkpath(f.path + QStringLiteral("-wal/x")));
        QVERIFY(fails([&] { f.backups.restore(backup); }));
        QCOMPARE(contents(f.path), QByteArray(5000, 'z'));
        QVERIFY(QDir(f.path + QStringLiteral("-wal/x")).exists());
        QCOMPARE(QFileInfo(f.path).dir().entryList({ QStringLiteral("*antes-de*"), QStringLiteral("*parcial*") }), QStringList());
    }

    // Un catálogo sano de una versión más moderna no se cambia por una copia vieja.
    void aNewerCatalogIsNotReplaced()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.close();
        QList<Migration> newer = builtInMigrations();
        newer.append({ newer.last().version + 1, QStringLiteral("futuro"), { QStringLiteral("CREATE TABLE futuro (a TEXT) STRICT") } });
        Store::open(f.path, newer).reset();
        const QByteArray before = contents(f.path);
        QVERIFY(fails([&] { f.backups.restore(backup); }));
        QCOMPARE(contents(f.path), before);
    }

    // Ni al abrir ni al recuperar se toca un fichero que no es un catálogo: puede ser un libro, o la
    // base de datos de Calibre.
    void foreignFilesAreNotTouched_data()
    {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("mode");
        QTest::newRow("una base de datos") << QStringLiteral("metadata.db") << QStringLiteral("delete");
        QTest::newRow("una base de datos con diario") << QStringLiteral("metadata.db") << QStringLiteral("wal");
        QTest::newRow("un libro") << QStringLiteral("El faro.epub") << QString();
        QTest::newRow("un libro vacío") << QStringLiteral("Nada.epub") << QStringLiteral("vacío");
    }

    void foreignFilesAreNotTouched()
    {
        QFETCH(QString, name);
        QFETCH(QString, mode);
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        QDir().mkpath(f.dir.filePath(QStringLiteral("ajena")));
        const QString path = f.dir.filePath(QStringLiteral("ajena/") + name);
        if (mode.isEmpty() || mode == QStringLiteral("vacío")) {
            QFile book(path);
            QVERIFY(book.open(QIODevice::WriteOnly));
            if (mode.isEmpty())
                book.write("PK\x03\x04 un libro que no es una base de datos");
        } else {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("ajena"));
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery(db).exec(QStringLiteral("PRAGMA journal_mode = ") + mode);
            QSqlQuery(db).exec(QStringLiteral("CREATE TABLE books (id INTEGER)"));
            db.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("ajena"));
        const QByteArray before = contents(path);
        const QStringList files = QFileInfo(path).dir().entryList(QDir::Files | QDir::Hidden);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(fails([&] { Store::open(path); }));
        QVERIFY2(timer.elapsed() < allowed(1000), qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(contents(path), before);
        QCOMPARE(QFileInfo(path).dir().entryList(QDir::Files | QDir::Hidden), files);
        QVERIFY(fails([&] { Backups(path).restore(backup); }));
        QCOMPARE(contents(path), before);
        QCOMPARE(QFileInfo(path).dir().entryList(QDir::Files | QDir::Hidden), files);
    }

    // Al acabarse la luz el fichero puede quedar vacío: si hay copias, no es un catálogo nuevo.
    void anEmptiedCatalogIsNotANewOne()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const QString backup = f.backups.make(*f.store, at(0));
        f.close();
        QFile(f.path).resize(0);
        try {
            f.reopen();
            QFAIL("se ha tomado por un catálogo nuevo");
        } catch (const Error &e) {
            QCOMPARE(e.kind(), Error::Kind::Damaged);
        }
        f.backups.restore(backup);
        f.reopen();
        QCOMPARE(f.collections(), QStringList { QStringLiteral("Uno") });
        // Sin copias, es que se cerró nada más empezar.
        const QString fresh = f.dir.filePath(QStringLiteral("otro/catalogo.sqlite"));
        QDir().mkpath(f.dir.filePath(QStringLiteral("otro")));
        QFile empty(fresh);
        QVERIFY(empty.open(QIODevice::WriteOnly));
        empty.close();
        QVERIFY(Store::open(fresh)->collections().isEmpty());
    }

    void theKindOfErrorIsKnown()
    {
        Fixture f;
        f.close();
        const QByteArray good = contents(f.path);
        QFile file(f.path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QByteArray(5000, 'z'));
        file.close();
        const auto kind = [&] {
            try {
                Store::open(f.path);
            } catch (const Error &e) {
                return e.kind();
            }
            return Error::Kind::Other;
        };
        QCOMPARE(kind(), Error::Kind::Damaged);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(good);
        file.close();
        QList<Migration> newer = builtInMigrations();
        newer.append({ newer.last().version + 1, QStringLiteral("futuro"), { QStringLiteral("CREATE TABLE futuro (a TEXT) STRICT") } });
        Store::open(f.path, newer).reset();
        QCOMPARE(kind(), Error::Kind::Newer);
    }

    // Mientras se recupera una copia, nadie abre el catálogo.
    void openingWaitsForARestore()
    {
        Fixture f;
        f.close();
        std::atomic<bool> held { false };
        std::thread other([&] {
            QLockFile lock(f.path + QStringLiteral(".bloqueo"));
            lock.setStaleLockTime(0);
            if (lock.lock()) {
                held = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(600));
            }
        });
        while (!held)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        QElapsedTimer timer;
        timer.start();
        f.reopen();
        const qint64 waited = timer.elapsed();
        other.join();
        QVERIFY2(waited > 300, qPrintable(QString::number(waited)));
    }

    // Un candado vacío, de un cierre a destiempo, no deja sin copias ni sin recuperar para siempre.
    void anEmptyLockIsNotForever()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        const auto empty = [](const QString &path) {
            QFile file(path);
            if (file.open(QIODevice::WriteOnly))
                file.setFileTime(QDateTime::currentDateTime().addDays(-1), QFileDevice::FileModificationTime);
        };
        QDir().mkpath(f.backups.folder());
        empty(f.backups.folder() + QStringLiteral("/.bloqueo"));
        const QString backup = f.backups.make(*f.store, at(0));
        QVERIFY(!backup.isEmpty());
        f.close();
        empty(f.path + QStringLiteral(".bloqueo"));
        f.backups.restore(backup);
        empty(f.path + QStringLiteral(".bloqueo"));
        QElapsedTimer timer;
        timer.start();
        f.reopen();
        QVERIFY(timer.elapsed() < allowed(5000));
    }

    // Recién abandonado tampoco: no se espera dos minutos a nadie.
    void anEmptyLockLeftJustNow()
    {
        Fixture f;
        f.close();
        QFile lock(f.path + QStringLiteral(".bloqueo"));
        QVERIFY(lock.open(QIODevice::WriteOnly));
        lock.close();
        QElapsedTimer timer;
        timer.start();
        f.reopen();
        QVERIFY2(timer.elapsed() < allowed(10000), qPrintable(QString::number(timer.elapsed())));
    }

#ifdef Q_OS_UNIX
    // Con el catálogo detrás de un enlace, sigue estando donde lo puso el usuario.
    void aLinkedCatalogStaysLinked()
    {
        Fixture f;
        f.add(QStringLiteral("Uno"));
        f.close();
        const QString link = f.dir.filePath(QStringLiteral("enlace/catalogo.sqlite"));
        QDir().mkpath(f.dir.filePath(QStringLiteral("enlace")));
        QVERIFY(QFile::link(f.path, link));
        f.store = Store::open(link);
        Backups backups(link);
        const QString backup = backups.make(*f.store, at(0));
        f.add(QStringLiteral("Dos"));
        // La carpeta que contiene el catálogo no puede ser una colección, se llegue por donde se llegue.
        QVERIFY(fails([&] { f.store->addCollection(QStringLiteral("Mala"), QFileInfo(f.path).absolutePath()); }));
        f.close();
        backups.restore(backup);
        QVERIFY(QFileInfo(link).isSymbolicLink());
        f.store = Store::open(f.path);
        QCOMPARE(f.collections(), QStringList { QStringLiteral("Uno") });
    }
#endif

    // Los nombres con signos de comodín no hacen que se limpie lo que no es suyo.
    void theNameIsNotAPattern()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath(QStringLiteral("c[ab]*.sqlite"));
#ifdef Q_OS_WIN
        QSKIP("Windows no admite ese nombre.");
#endif
        const auto store = Store::open(path);
        Backups backups(path);
        QDir().mkpath(backups.folder());
        QFile other(backups.folder() + QStringLiteral("/ca-otra-cosa.parcial"));
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.close();
        QVERIFY(!backups.make(*store, at(0)).isEmpty());
        QVERIFY(other.exists());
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
