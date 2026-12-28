// Quitar lo que sobra de los libros repetidos, y los que tienen algún problema: qué sobra, y que no se quite nada que
// no se deba.

#include "TimeLimit.hpp"
#include "libros/Cleanup.hpp"
#include "libros/Errors.hpp"
#include "libros/Hash.hpp"
#include "libros/Resolve.hpp"
#include "libros/Scanner.hpp"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QLockFile>
#include <QRandomGenerator>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <functional>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

using namespace libros;
using libros::test::allowed;

using Reason = KeptFile::Reason;
using Stop = CleanupSummary::Stop;

namespace {

// Una carpeta que hace de papelera.
struct FakeTrash : Trash {
    QString folder;
    bool available = true;
    QString without = {}; // donde no la hay
    bool works = true;
    bool tells = true; // dice dónde lo deja
    int moved = 0;
    std::function<void()> afterMoving = {};

    bool isAvailable(const QString &path) override { return available && (without.isEmpty() || !path.contains(without)); }
    std::optional<QString> move(const QString &path) override
    {
        const QString target = QStringLiteral("%1/%2").arg(folder).arg(++moved);
        if (!works || !QFile::rename(path, target))
            return std::nullopt;
        if (afterMoving)
            afterMoving();
        return tells ? target : QString();
    }
    bool restore(const QString &trashed, const QString &path) override { return QFile::rename(trashed, path); }
};

// Dice lo que le pasa a un fichero según por qué palabra empiece.
struct FakeReader : FormatReader {
    explicit FakeReader(const QString &format, const bool &cured)
        : format_(format)
        , cured_(cured)
    {
    }
    QString format() const override { return format_; }
    QStringList extensions() const override { return { format_ }; }
    int version() const override { return 1; }
    bool extractsMetadata() const override { return true; }
    bool matchesSignature(const QByteArray &head) const override { return !head.startsWith("ajeno"); }
    ReadResult read(QIODevice &device) const override
    {
        const QByteArray data = device.readAll();
        ReadResult result;
        if (cured_)
            return result;
        if (data.startsWith("roto")) {
            result.readable = false;
            result.issue = IssueType::Corrupt;
        } else if (data.startsWith("protegido")) {
            result.issue = IssueType::Protected;
        }
        return result;
    }

private:
    QString format_;
    const bool &cured_; // como si ahora se leyera bien
};

struct Fixture {
    QTemporaryDir dir;
    bool cured = false;
    ReaderRegistry readers;
    std::unique_ptr<Store> store;
    Collection collection;
    FakeTrash trash;

    Fixture()
    {
        QDir(dir.path()).mkpath(QStringLiteral("a"));
        QDir(dir.path()).mkpath(QStringLiteral("papelera"));
        trash.folder = path(QStringLiteral("papelera"));
        store = Store::open(path(QStringLiteral("datos/c.sqlite")));
        collection = store->addCollection(QStringLiteral("Mis libros"), path(QStringLiteral("a")));
        for (const char *format : { "epub", "mobi", "rar" })
            readers.add(std::make_unique<FakeReader>(QLatin1String(format), cured));
    }

    QString path(const QString &relative) const { return dir.filePath(relative); }

    void write(const QString &relative, const QByteArray &data) const
    {
        QDir().mkpath(QFileInfo(path(relative)).absolutePath());
        QFile f(path(relative));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }

    // Un fichero de verdad, y lo que diría de él el escáner. Devuelve su número.
    qint64 add(const QString &name, const QByteArray &data, const QString &title = QStringLiteral("El faro"))
    {
        write(QStringLiteral("a/") + name, data);
        QFile f(path(QStringLiteral("a/") + name));
        if (!f.open(QIODevice::ReadOnly))
            return 0;
        const QFileInfo info(f.fileName());
        FileData file;
        file.path = name;
        file.format = info.suffix();
        file.size = info.size();
        file.mtimeMs = info.lastModified().toMSecsSinceEpoch();
        file.quickHash = quickHash(f);
        file.readerVersion = 1;
        BookMetadata m;
        m.title = title;
        m.contributors.append({ QStringLiteral("Julio Ferrán"), {}, Role::Author });
        const qint64 id = store->insertBook(
            collection.id, file, resolveBook(m, std::nullopt, {}, name, [](const QString &) { return false; }));
        f.seek(0);
        store->setFullHash(id, *fullHash(f));
        return id;
    }

    // Uno al que le pasa algo, y lo que diría de él el escáner.
    qint64 addFaulty(const QString &name, const QByteArray &data)
    {
        const qint64 id = add(name, data, name);
        const std::optional<IssueType> type = currentIssue(path(QStringLiteral("a")), name, readers);
        Issue issue;
        issue.collectionId = collection.id;
        issue.fileId = id;
        issue.path = name;
        issue.type = type.value_or(IssueType::NameClash);
        issue.details = QStringLiteral("detalle");
        store->addIssue(issue);
        if (type != IssueType::Protected) {
            const KnownFile known = *store->knownFile(id);
            FileData file;
            file.path = name;
            file.format = known.format;
            file.size = known.size;
            file.mtimeMs = known.mtimeMs;
            file.quickHash = data.isEmpty() ? std::nullopt : known.quickHash;
            file.readerVersion = 1;
            store->markUnreadable(id, file);
        }
        return id;
    }

    // Los que tienen alguno de esos problemas, como si el usuario los marcara.
    QList<Discard> faulty(const QList<IssueType> &types)
    {
        QList<Discard> all;
        const QList<Issue> issues = listIssues(*store, trash);
        for (const Issue &issue : issues) {
            if (issue.removable && types.contains(issue.type))
                all.append({ *issue.fileId, 0, DiscardReason::Faulty, !issue.recoverable, issue.type, issue.stamp });
        }
        return all;
    }

    bool exists(const QString &name) const { return QFileInfo::exists(path(QStringLiteral("a/") + name)); }

    QStringList files() const
    {
        QStringList out;
        QDirIterator it(path(QStringLiteral("a")), QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext())
            out << QDir(path(QStringLiteral("a"))).relativeFilePath(it.next());
        out.sort();
        return out;
    }

    QList<Discard> plan(const CleanupRules &rules = {})
    {
        QList<Discard> all;
        const QList<RepeatedBook> books = repeatedBooks(*store, trash);
        for (const RepeatedBook &book : books)
            all += planCleanup(book, rules);
        return all;
    }

    CleanupSummary clean(const QList<Discard> &discards) { return cleanUp(*store, trash, readers, discards); }

    QString state(qint64 file)
    {
        return store->scalar(QStringLiteral("SELECT estado FROM fichero WHERE id = ?"), { file }).toString();
    }
    int visible() { return store->scalar(QStringLiteral("SELECT count(*) FROM obra WHERE visible = 1")).toInt(); }
};

RepeatedFile file(qint64 id, const QString &format, qint64 size, bool cover = false, std::optional<quint64> hash = {})
{
    RepeatedFile f;
    f.id = id;
    f.format = format;
    f.size = size;
    f.cover = cover;
    f.hash = hash;
    return f;
}

// «quitado<quedado», en orden.
QStringList text(const QList<Discard> &discards)
{
    QStringList out;
    for (const Discard &d : discards)
        out << QStringLiteral("%1<%2").arg(d.file).arg(d.keeper);
    return out;
}

const QString epub = QStringLiteral("epub");
const QString mobi = QStringLiteral("mobi");
const QString pdf = QStringLiteral("pdf");

CleanupRules only(const QStringList &formats)
{
    CleanupRules rules;
    rules.identical = false;
    rules.formats = formats;
    return rules;
}

CleanupRules only(KeepFirst first)
{
    CleanupRules rules;
    rules.identical = false;
    rules.sameFormat = first;
    return rules;
}

} // namespace

class TestCleanup : public QObject {
    Q_OBJECT

private slots:
    void chosenFormatsGoIfThereIsAnother()
    {
        const RepeatedBook book { {}, { file(1, epub, 100), file(2, mobi, 200), file(3, pdf, 300) } };
        QCOMPARE(text(planCleanup(book, only(QStringList { mobi }))), QStringList { QStringLiteral("2<3") });
        QCOMPARE(text(planCleanup(book, only({ mobi, pdf }))),
            (QStringList { QStringLiteral("2<1"), QStringLiteral("3<1") }));
        // Si están marcados todos los que hay, no se quita ninguno.
        QVERIFY(planCleanup(book, only({ epub, mobi, pdf })).isEmpty());
        QVERIFY(planCleanup({ {}, { file(1, mobi, 100), file(2, mobi, 200) } }, only(QStringList { mobi })).isEmpty());
        QVERIFY(planCleanup(book, only(QStringList {})).isEmpty());
        QVERIFY(planCleanup(book, only(QStringList { mobi })).first().reason == DiscardReason::OtherFormat);
    }

    void bestOfTheSameFormatStays()
    {
        const RepeatedBook book { {},
            { file(1, epub, 900), file(2, epub, 100, true), file(3, epub, 200, true), file(4, mobi, 50) } };
        QCOMPARE(text(planCleanup(book, only(KeepFirst::WithCover))),
            (QStringList { QStringLiteral("1<3"), QStringLiteral("2<3") }));
        QCOMPARE(text(planCleanup(book, only(KeepFirst::Largest))),
            (QStringList { QStringLiteral("2<1"), QStringLiteral("3<1") }));
        // A igual tamaño, el que tiene portada.
        const RepeatedBook tie { {}, { file(1, epub, 100), file(2, epub, 100, true) } };
        QCOMPARE(text(planCleanup(tie, only(KeepFirst::Largest))), QStringList { QStringLiteral("1<2") });
        // Si empatan en todo pero no son idénticos, se quedan los dos.
        const RepeatedBook same { {}, { file(1, epub, 100, false, 5), file(2, epub, 100, false, 6) } };
        for (const KeepFirst first : { KeepFirst::WithCover, KeepFirst::Largest }) {
            CleanupRules rules = only(first);
            rules.identical = true;
            QVERIFY(planCleanup(same, rules).isEmpty());
        }
    }

    void oneOfTheIdenticalStays()
    {
        RepeatedBook book { {},
            { file(1, epub, 100, false, 5), file(2, epub, 100, false, 5), file(3, epub, 100, false, 5),
                file(4, epub, 100) } };
        QCOMPARE(text(planCleanup(book, {})), (QStringList { QStringLiteral("2<1"), QStringLiteral("3<1") }));
        book.files[2].principal = true;
        QCOMPARE(text(planCleanup(book, {})), (QStringList { QStringLiteral("1<3"), QStringLiteral("2<3") }));
        CleanupRules none;
        none.identical = false;
        QVERIFY(planCleanup(book, none).isEmpty());
    }

    // Una traducción, u otro número de la serie, no es el mismo libro aunque se titule igual.
    void otherLanguagesAndNumbersAreOtherBooks()
    {
        RepeatedBook book { {}, { file(1, epub, 100), file(2, mobi, 200), file(3, epub, 300) } };
        book.files[0].language = QStringLiteral("es");
        book.files[1].language = QStringLiteral("en");
        QVERIFY(planCleanup(book, only(QStringList { mobi })).isEmpty()); // y del tercero no se sabe
        QVERIFY(planCleanup(book, only(KeepFirst::Largest)).isEmpty());
        book.files[2].language = QStringLiteral("es");
        QCOMPARE(text(planCleanup(book, only(KeepFirst::Largest))), QStringList { QStringLiteral("1<3") });
        book.files[1].language.clear();
        QCOMPARE(text(planCleanup(book, only(QStringList { mobi }))), QStringList { QStringLiteral("2<3") });
        book.files[0].position = 1;
        book.files[2].position = 2;
        QVERIFY(planCleanup(book, only(KeepFirst::Largest)).isEmpty());
        // Los idénticos lo son, se diga lo que se diga de ellos.
        book.files[0].hash = book.files[2].hash = 7;
        book.files[0].size = book.files[2].size;
        QCOMPARE(text(planCleanup(book, {})), QStringList { QStringLiteral("3<1") });
    }

    void whatCalibreHasStays()
    {
        RepeatedBook book { {}, { file(1, epub, 100, false, 5), file(2, epub, 100, false, 5), file(3, mobi, 100) } };
        book.files[1].external = book.files[2].external = true;
        CleanupRules rules;
        rules.formats = QStringList { mobi };
        QCOMPARE(text(planCleanup(book, rules)), QStringList { QStringLiteral("1<2") });
        rules.external = true;
        QCOMPARE(text(planCleanup(book, rules)), (QStringList { QStringLiteral("1<2"), QStringLiteral("3<2") }));
    }

    // Con cualquier regla: queda alguno, y el que se dice que se queda es de los que quedan.
    void somethingAlwaysStays()
    {
        QRandomGenerator random(7);
        const QStringList formats { epub, mobi, pdf };
        const QStringList languages { QString(), QStringLiteral("es"), QStringLiteral("en") };
        for (int round = 0; round < 20000; ++round) {
            RepeatedBook book;
            const int count = 2 + int(random.bounded(6));
            for (int i = 0; i < count; ++i) {
                RepeatedFile f = file(i + 1, formats[random.bounded(3)], 1 + random.bounded(3), random.bounded(2));
                if (random.bounded(3))
                    f.hash = random.bounded(3);
                f.language = languages[random.bounded(round % 2 ? 1 : 3)];
                if (random.bounded(4) == 0)
                    f.position = random.bounded(2);
                f.external = random.bounded(4) == 0;
                book.files.append(f);
            }
            CleanupRules rules;
            rules.identical = random.bounded(2);
            rules.external = random.bounded(2);
            if (random.bounded(3))
                rules.sameFormat = random.bounded(2) ? KeepFirst::Largest : KeepFirst::WithCover;
            for (const QString &format : formats) {
                if (random.bounded(2))
                    rules.formats << format;
            }
            const QList<Discard> discards = planCleanup(book, rules);
            QSet<qint64> gone;
            for (const Discard &d : discards) {
                QVERIFY(!gone.contains(d.file));
                gone << d.file;
            }
            QVERIFY(gone.size() < count);
            for (const Discard &d : discards) {
                QVERIFY(!gone.contains(d.keeper));
                const RepeatedFile &a = book.files[d.file - 1];
                const RepeatedFile &b = book.files[d.keeper - 1];
                QVERIFY(rules.external || !a.external);
                const bool identical = a.hash && a.hash == b.hash && a.size == b.size;
                QCOMPARE(d.reason == DiscardReason::Identical, identical);
            }
        }
    }

    void repeatedGoToTheTrashAndComeBack()
    {
        Fixture f;
        const qint64 one = f.add(QStringLiteral("uno.epub"), "contenido");
        const qint64 two = f.add(QStringLiteral("Sur/dos.epub"), "contenido");
        f.add(QStringLiteral("otro.epub"), "otro", QStringLiteral("La goleta"));
        const QStringList before = f.files();
        const QList<Discard> plan = f.plan();
        QCOMPARE(text(plan), QStringList { QStringLiteral("%1<%2").arg(two).arg(one) });
        QVERIFY(!plan.first().permanent);

        const CleanupSummary summary = f.clean(plan);
        QVERIFY(summary.stop == Stop::None);
        QCOMPARE(summary.trashed, 1);
        QCOMPARE(summary.deleted, 0);
        QVERIFY(summary.kept.isEmpty());
        QCOMPARE(f.files(), (QStringList { QStringLiteral("otro.epub"), QStringLiteral("uno.epub") }));
        QCOMPARE(f.state(two), QStringLiteral("desaparecido"));
        QCOMPARE(f.visible(), 2);
        QVERIFY(f.plan().isEmpty());

        int lost = -1;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 0);
        QCOMPARE(f.files(), before);
        QCOMPARE(f.state(two), QStringLiteral("presente"));
        QCOMPARE(f.visible(), 3);

        const qint64 undone = f.store->lastUndone()->id;
        QCOMPARE(
            cleanUp(*f.store, f.trash, f.readers, f.store->discardsToRedo(undone), nullptr, {}, undone).trashed, 1);
        QCOMPARE(f.files().size(), 2);
        QVERIFY(!f.store->lastUndone());
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    void theTrashWasEmptied()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QStringLiteral("b.epub"), "uno");
        f.add(QStringLiteral("c.epub"), "uno");
        QCOMPARE(f.clean(f.plan()).trashed, 2);
        QVERIFY(QFile::remove(f.trash.folder + QStringLiteral("/1")));
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 1);
        QCOMPARE(f.files(), (QStringList { QStringLiteral("a.epub"), QStringLiteral("c.epub") }));
        QVERIFY(f.store->integrityProblems().isEmpty());
        // Rehacerlo es quitar el que volvió, sin quejarse del otro.
        const qint64 undone = f.store->lastUndone()->id;
        const CleanupSummary again
            = cleanUp(*f.store, f.trash, f.readers, f.store->discardsToRedo(undone), nullptr, {}, undone);
        QCOMPARE(again.trashed, 1);
        QVERIFY(again.kept.isEmpty());
        QCOMPARE(f.files(), QStringList { QStringLiteral("a.epub") });
    }

    // En su sitio hay otra cosa: no se pisa.
    void comingBackOverwritesNothing()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QStringLiteral("b.epub"), "uno");
        f.clean(f.plan());
        f.write(QStringLiteral("a/b.epub"), "nuevo");
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 1);
        QFile now(f.path(QStringLiteral("a/b.epub")));
        QVERIFY(now.open(QIODevice::ReadOnly));
        QCOMPARE(now.readAll(), QByteArray("nuevo"));
    }

    void withoutTrashItIsDeletedOnlyIfWarned()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        const qint64 two = f.add(QStringLiteral("b.epub"), "uno");
        const QList<Discard> unaware = f.plan();
        f.trash.available = false;
        CleanupSummary summary = f.clean(unaware);
        QCOMPARE(summary.trashed + summary.deleted, 0);
        QVERIFY(summary.kept.value(0).reason == Reason::NoTrash);
        QVERIFY(f.exists(QStringLiteral("b.epub")));

        const QList<Discard> plan = f.plan();
        QVERIFY(plan.first().permanent);
        summary = f.clean(plan);
        QCOMPARE(summary.deleted, 1);
        QCOMPARE(f.files(), QStringList { QStringLiteral("a.epub") });
        QCOMPARE(f.trash.moved, 0);
        QCOMPARE(f.state(two), QStringLiteral("desaparecido"));
        QCOMPARE(f.store->lastChange()->lost, 1);
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 1);
        QVERIFY(!f.store->lastChange());
    }

    // Desde que se hizo la lista ha pasado algo: ante la duda, no se quita.
    void doubtfulFilesAreKept_data()
    {
        QTest::addColumn<QString>("what");
        QTest::addColumn<int>("reason");
        QTest::newRow("cambiado") << "changed" << int(Reason::Changed);
        QTest::newRow("ya no está") << "gone" << int(Reason::Changed);
        QTest::newRow("sin el que se queda") << "keeper gone" << int(Reason::KeeperChanged);
        QTest::newRow("cambiado el que se queda") << "keeper changed" << int(Reason::KeeperChanged);
        QTest::newRow("cambiado por dentro") << "same date" << int(Reason::Different);
        QTest::newRow("la papelera no puede") << "fails" << int(Reason::Failed);
        QTest::newRow("eran el mismo") << "same file" << int(Reason::KeeperChanged);
        QTest::newRow("enlace") << "link" << int(Reason::Changed);
        QTest::newRow("enlace el que se queda") << "keeper link" << int(Reason::KeeperChanged);
        QTest::newRow("dos nombres") << "hard link" << int(Reason::SameFile);
    }

    void doubtfulFilesAreKept()
    {
        QFETCH(QString, what);
        QFETCH(int, reason);
        Fixture f;
        // Mayor que lo que mira la huella rápida.
        const QByteArray data(3 * int(quickHashBlock), 'x');
        f.add(QStringLiteral("a.epub"), data);
        f.add(QStringLiteral("b.epub"), data);
        const QString keeper = f.path(QStringLiteral("a/a.epub"));
        const QString other = f.path(QStringLiteral("a/b.epub"));
        QList<Discard> plan = f.plan();
        QCOMPARE(plan.size(), 1);

        const auto link = [](const QString &path, const QString &target) {
#ifdef Q_OS_WIN
            Q_UNUSED(path)
            Q_UNUSED(target)
            return false;
#else
            return QFile::remove(path) && QFile::link(target, path);
#endif
        };
        if (what == QLatin1String("changed")) {
            f.write(QStringLiteral("a/b.epub"), data + "más");
        } else if (what == QLatin1String("gone")) {
            QVERIFY(QFile::remove(other));
        } else if (what == QLatin1String("keeper gone")) {
            QVERIFY(QFile::remove(keeper));
        } else if (what == QLatin1String("keeper changed")) {
            f.write(QStringLiteral("a/a.epub"), "otra cosa");
        } else if (what == QLatin1String("same date")) {
            // Por el centro, y con el tamaño y la fecha de antes.
            const QDateTime date = QFileInfo(other).lastModified();
            QFile file(other);
            QVERIFY(file.open(QIODevice::ReadWrite) && file.seek(data.size() / 2));
            file.write("y");
            file.flush();
            QVERIFY(file.setFileTime(date, QFileDevice::FileModificationTime));
        } else if (what == QLatin1String("fails")) {
            f.trash.works = false;
        } else if (what == QLatin1String("same file")) {
            // La misma carpeta por dos sitios: al irse uno se va el otro.
            f.trash.afterMoving = [&] { QFile::rename(keeper, keeper + QStringLiteral(".ido")); };
        } else if (what == QLatin1String("link")) {
            if (!link(other, keeper))
                QSKIP("Sin enlaces en este sistema.");
        } else if (what == QLatin1String("keeper link")) {
            if (!link(keeper, other))
                QSKIP("Sin enlaces en este sistema.");
        } else {
#ifdef Q_OS_WIN
            QSKIP("Solo en Linux.");
#else
            // El segundo pasa a ser otro nombre del primero, y el catálogo lo sabe.
            QVERIFY(QFile::remove(other));
            QCOMPARE(::link(QFile::encodeName(keeper).constData(), QFile::encodeName(other).constData()), 0);
            f.store->relocateFile(plan.first().file, f.collection.id, QStringLiteral("b.epub"),
                QFileInfo(other).lastModified().toMSecsSinceEpoch());
            const KnownFile known = *f.store->knownFile(plan.first().file);
            plan.first().seen = { known.size, known.mtimeMs, known.quickHash };
#endif
        }
        const QStringList before = f.files();
        const CleanupSummary summary = f.clean(plan);
        QCOMPARE(summary.trashed + summary.deleted, 0);
        QCOMPARE(summary.kept.size(), 1);
        QCOMPARE(int(summary.kept.first().reason), reason);
        if (what != QLatin1String("same file"))
            QCOMPARE(f.files(), before);
        else
            QVERIFY(f.exists(QStringLiteral("b.epub")));
        QVERIFY(!f.store->lastChange());
    }

    void filesThatGoWithOthersAreKept()
    {
        Fixture f;
        f.add(QStringLiteral("a.html"), "página");
        f.add(QStringLiteral("b.html"), "página");
        QDir(f.path(QStringLiteral("a"))).mkdir(QStringLiteral("b_files"));
        f.add(QStringLiteral("c.rar"), "tomo", QStringLiteral("Mareas"));
        f.add(QStringLiteral("d.rar"), "tomo", QStringLiteral("Mareas"));
        f.write(QStringLiteral("a/d.r00"), "más tomo");
        // En otro idioma, y en mayúsculas.
        f.add(QStringLiteral("e.html"), "otra página", QStringLiteral("Bahía"));
        f.add(QStringLiteral("f.html"), "otra página", QStringLiteral("Bahía"));
        QDir(f.path(QStringLiteral("a"))).mkdir(QStringLiteral("f_arquivos"));
        f.add(QStringLiteral("G.rar"), "otro tomo", QStringLiteral("Dunas"));
        f.add(QStringLiteral("H.rar"), "otro tomo", QStringLiteral("Dunas"));
        f.write(QStringLiteral("a/H.R00"), "más del otro tomo");
        const CleanupSummary summary = f.clean(f.plan());
        QCOMPARE(summary.trashed, 0);
        QCOMPARE(summary.kept.size(), 4);
        for (const KeptFile &kept : summary.kept)
            QVERIFY(kept.reason == Reason::Companions);
    }

    void stoppingKeepsWhatWasDone()
    {
        Fixture f;
        for (int i = 0; i < 6; ++i)
            f.add(QStringLiteral("%1.epub").arg(i), "uno");
        std::atomic<bool> cancel { false };
        const CleanupSummary summary
            = cleanUp(*f.store, f.trash, f.readers, f.plan(), &cancel, [&](const CleanupProgress &p) {
                  if (p.done >= 1)
                      cancel = true;
              });
        QVERIFY(summary.stop == Stop::Cancelled);
        QCOMPARE(summary.trashed, 1);
        QCOMPARE(f.files().size(), 5);
        QCOMPARE(f.store->lastChange()->count, 1);
    }

    // El sistema no dice dónde lo ha dejado: puede haberlo borrado. No se sigue.
    void unknownDestinationStops()
    {
        Fixture f;
        for (int i = 0; i < 4; ++i)
            f.add(QStringLiteral("%1.epub").arg(i), "uno");
        f.trash.tells = false;
        const CleanupSummary summary = f.clean(f.plan());
        QVERIFY(summary.stop == Stop::Unknown);
        QCOMPARE(summary.trashed, 1);
        QCOMPARE(f.files().size(), 3);
    }

    // Se van los del problema elegido, y solo esos; y vuelven como estaban.
    void faultyFilesGoByProblem()
    {
        Fixture f;
        f.add(QStringLiteral("bueno.epub"), "bueno");
        const qint64 broken = f.addFaulty(QStringLiteral("Sur/roto.epub"), "roto uno");
        f.addFaulty(QStringLiteral("vacío.epub"), "");
        f.addFaulty(QStringLiteral("protegido.epub"), "protegido");
        f.addFaulty(QStringLiteral("ajeno.epub"), "ajeno");
        const auto problems = [&] {
            QStringList out;
            const QList<Issue> issues = f.store->issues();
            for (const Issue &issue : issues)
                out << issueCode(issue.type) + issue.path + issue.details + issue.date;
            return out;
        };
        const QStringList before = problems();
        const QStringList files = f.files();
        QCOMPARE(before.size(), 4);

        const CleanupSummary summary = f.clean(f.faulty({ IssueType::Corrupt, IssueType::Empty }));
        QVERIFY(summary.stop == Stop::None);
        QVERIFY(summary.kept.isEmpty());
        QCOMPARE(summary.trashed, 2);
        QCOMPARE(f.files(),
            (QStringList {
                QStringLiteral("ajeno.epub"), QStringLiteral("bueno.epub"), QStringLiteral("protegido.epub") }));
        QCOMPARE(f.state(broken), QStringLiteral("desaparecido"));
        QCOMPARE(f.visible(), 3);
        QCOMPARE(problems().size(), 2);

        int lost = -1;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 0);
        QCOMPARE(f.files(), files);
        QCOMPARE(problems(), before);
        QCOMPARE(f.state(broken), QStringLiteral("ilegible"));
        QCOMPARE(f.visible(), 5);

        const qint64 undone = f.store->lastUndone()->id;
        QCOMPARE(
            cleanUp(*f.store, f.trash, f.readers, f.store->discardsToRedo(undone), nullptr, {}, undone).trashed, 2);
        QCOMPARE(f.files().size(), 3);

        QCOMPARE(f.clean(f.faulty({ IssueType::Protected, IssueType::WrongFormat })).trashed, 2);
        QCOMPARE(f.files(), QStringList { QStringLiteral("bueno.epub") });
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // El catálogo recuerda lo que había antes de quedarse vacío, pero en el disco ya no hay nada que perder.
    void emptiedFilesCanGo()
    {
        Fixture f;
        const qint64 id = f.add(QStringLiteral("a.epub"), "antes tenía algo");
        f.write(QStringLiteral("a/a.epub"), "");
        FileData file;
        file.path = QStringLiteral("a.epub");
        f.store->markUnreadable(id, file);
        Issue issue;
        issue.collectionId = f.collection.id;
        issue.fileId = id;
        issue.path = file.path;
        issue.type = IssueType::Empty;
        f.store->addIssue(issue);
        const QList<Discard> plan = f.faulty({ IssueType::Empty });
        QCOMPARE(plan.size(), 1);
        // Si vuelve a tener algo, se queda.
        f.write(QStringLiteral("a/a.epub"), "otra vez");
        QCOMPARE(f.clean(plan).trashed, 0);
        QVERIFY(f.exists(QStringLiteral("a.epub")));
        f.write(QStringLiteral("a/a.epub"), "");
        QCOMPARE(f.clean(plan).trashed, 1);
        QVERIFY(f.files().isEmpty());
    }

    void faultyWithoutTrashIsDeletedOnlyIfWarned()
    {
        Fixture f;
        f.addFaulty(QStringLiteral("a.epub"), "roto");
        const QList<Discard> unaware = f.faulty({ IssueType::Corrupt });
        f.trash.available = false;
        const CleanupSummary summary = f.clean(unaware);
        QVERIFY(summary.kept.value(0).reason == Reason::NoTrash);
        QVERIFY(f.exists(QStringLiteral("a.epub")));
        QCOMPARE(f.clean(f.faulty({ IssueType::Corrupt })).deleted, 1);
        QVERIFY(f.files().isEmpty());
        QCOMPARE(f.trash.moved, 0);
    }

    // No hay otro que se quede en su lugar: si no es seguro que siga mal, no se quita.
    void doubtfulFaultyFilesAreKept_data()
    {
        QTest::addColumn<QString>("what");
        QTest::addColumn<int>("reason");
        QTest::newRow("cambiado") << "changed" << int(Reason::Changed);
        QTest::newRow("ya no está") << "gone" << int(Reason::Changed);
        QTest::newRow("enlace") << "link" << int(Reason::Changed);
        QTest::newRow("la carpeta no se ve") << "hidden" << int(Reason::Changed);
        QTest::newRow("ya se lee bien") << "cured" << int(Reason::Recovered);
        QTest::newRow("el catálogo ya no lo dice") << "forgotten" << int(Reason::Recovered);
        QTest::newRow("le pasa otra cosa") << "other" << int(Reason::Recovered);
        QTest::newRow("no se sabe qué se vio") << "unknown" << int(Reason::Recovered);
        QTest::newRow("no es culpa del libro") << "permission" << int(Reason::Recovered);
        QTest::newRow("la papelera no puede") << "fails" << int(Reason::Failed);
        QTest::newRow("un volumen de varios") << "volumes" << int(Reason::Companions);
    }

    void doubtfulFaultyFilesAreKept()
    {
        QFETCH(QString, what);
        QFETCH(int, reason);
        Fixture f;
        const QString name
            = what == QLatin1String("volumes") ? QStringLiteral("a.part1.rar") : QStringLiteral("a.epub");
        const qint64 id = f.addFaulty(name, "roto");
        const QString path = f.path(QStringLiteral("a/") + name);
        QList<Discard> plan = f.faulty({ IssueType::Corrupt });
        QCOMPARE(plan.size(), 1);
        if (what == QLatin1String("changed")) {
            f.write(QStringLiteral("a/a.epub"), "roto, pero otro");
        } else if (what == QLatin1String("gone")) {
            QVERIFY(QFile::remove(path));
        } else if (what == QLatin1String("link")) {
#ifdef Q_OS_WIN
            QSKIP("Sin enlaces en este sistema.");
#else
            QVERIFY(QFile::rename(path, f.path(QStringLiteral("otro"))));
            QVERIFY(QFile::link(f.path(QStringLiteral("otro")), path));
#endif
        } else if (what == QLatin1String("hidden")) {
            f.store->setAccessible(id, false);
        } else if (what == QLatin1String("cured")) {
            f.cured = true;
        } else if (what == QLatin1String("forgotten")) {
            f.store->clearFileIssues(id);
        } else if (what == QLatin1String("other")) {
            plan[0].issue = IssueType::Protected;
        } else if (what == QLatin1String("unknown")) {
            plan[0].issue.reset();
        } else if (what == QLatin1String("permission")) {
            plan[0].issue = IssueType::NoPermission;
        } else if (what == QLatin1String("fails")) {
            f.trash.works = false;
        } else {
            f.write(QStringLiteral("a/A.PART2.rar"), "el resto");
        }
        const QStringList before = f.files();
        const CleanupSummary summary = f.clean(plan);
        QCOMPARE(summary.trashed + summary.deleted, 0);
        QCOMPARE(summary.kept.size(), 1);
        QCOMPARE(int(summary.kept.first().reason), reason);
        QCOMPARE(f.files(), before);
        QVERIFY(!f.store->lastChange());
    }

    // Un volumen que se ha quedado solo no va con nadie.
    void aLonelyVolumeCanGo()
    {
        Fixture f;
        f.addFaulty(QStringLiteral("a.part1.rar"), "roto");
        f.write(QStringLiteral("a/b.part2.rar"), "de otro");
        QCOMPARE(f.clean(f.faulty({ IssueType::Corrupt })).trashed, 1);
        QCOMPARE(f.files(), QStringList { QStringLiteral("b.part2.rar") });
    }

    // Con un catálogo grande, la lista sale enseguida, y apuntar miles de una vez también.
    void manyRepeatedAreNotSlow()
    {
        Fixture f;
        constexpr int books = 3000;
        {
            Store::Transaction transaction(*f.store);
            for (int i = 0; i < books; ++i) {
                FileData file;
                file.path = QStringLiteral("%1.epub").arg(i);
                file.format = epub;
                file.size = 1000;
                file.quickHash = quint64(i);
                file.readerVersion = 1;
                BookMetadata m;
                m.title = QStringLiteral("Libro %1").arg(i / 2);
                m.contributors.append({ QStringLiteral("Eva Nadal"), {}, Role::Author });
                const qint64 id = f.store->insertBook(f.collection.id, file,
                    resolveBook(m, std::nullopt, {}, file.path, [](const QString &) { return false; }));
                f.store->setFullHash(id, quint64(i / 2));
            }
            transaction.commit();
        }
        QElapsedTimer timer;
        timer.start();
        const QList<Discard> plan = f.plan();
        QCOMPARE(plan.size(), books / 2);
        QVERIFY2(timer.elapsed() < allowed(1500), qPrintable(QString::number(timer.elapsed())));
        QList<Discarded> gone;
        for (const Discard &discard : plan)
            gone.append({ discard, QStringLiteral("p") });
        timer.start();
        QCOMPARE(f.store->discardFiles(gone), books / 2);
        QVERIFY2(timer.elapsed() < allowed(8000), qPrintable(QString::number(timer.elapsed())));
        QSet<qint64> back;
        for (const DiscardedFile &file : f.store->discardedIn(f.store->lastChange()->id))
            back << file.file;
        timer.start();
        QVERIFY(f.store->undo(0, back));
        QVERIFY2(timer.elapsed() < allowed(8000), qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(f.visible(), books);
    }

    // Mientras otro programa escanea no se toca nada.
    void notWhileScanning()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QStringLiteral("b.epub"), "uno");
        QLockFile lock(f.store->scanLockPath());
        QVERIFY(lock.tryLock(0));
        QVERIFY_THROWS_EXCEPTION(Error, f.clean(f.plan()));
        QCOMPARE(f.files().size(), 2);
    }

    // Entre la lista y «Quitar» pasa un escaneo, y en el mismo sitio hay ahora otro libro: para el catálogo todo está
    // bien, pero no es lo que vio el usuario.
    void theListIsOld_data()
    {
        QTest::addColumn<QString>("changed");
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<int>("reason");
        QTest::newRow("el que se queda") << "a.epub" << QByteArray("otro libro, y más grande") << int(Reason::KeeperChanged);
        QTest::newRow("protegido el que se queda")
            << "a.epub" << QByteArray("protegido ahora, y más grande") << int(Reason::KeeperChanged);
        QTest::newRow("el que se quita") << "b.epub" << QByteArray("otro") << int(Reason::Changed);
    }

    void theListIsOld()
    {
        QFETCH(QString, changed);
        QFETCH(QByteArray, data);
        QFETCH(int, reason);
        CleanupRules largest;
        largest.sameFormat = KeepFirst::Largest;
        const auto rescan = [](Fixture &f) { Scanner(*f.store, f.readers).scan(f.collection.id); };
        for (const bool redoing : { false, true }) {
            Fixture f;
            f.add(QStringLiteral("a.epub"), "el más grande de los dos");
            f.add(QStringLiteral("b.epub"), "el menor");
            rescan(f);
            const QList<Discard> plan = f.plan(largest);
            QCOMPARE(text(plan).size(), 1);
            qint64 undone = 0;
            if (redoing) {
                QCOMPARE(f.clean(plan).trashed, 1);
                int lost = 0;
                QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
                QCOMPARE(lost, 0);
                undone = f.store->lastUndone()->id;
            }
            f.write(QStringLiteral("a/") + changed, data);
            rescan(f);
            const CleanupSummary summary = redoing
                ? cleanUp(*f.store, f.trash, f.readers, f.store->discardsToRedo(undone), nullptr, {}, undone)
                : f.clean(plan);
            QCOMPARE(summary.trashed + summary.deleted, 0);
            QCOMPARE(int(summary.kept.value(0).reason), reason);
            QCOMPARE(f.files().size(), 2);
        }
    }

    // Con el disco desconectado, ni se deshace ni se rehace, pero tampoco se olvida.
    void undoingWaitsForTheDisk()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QStringLiteral("b.epub"), "uno");
        QCOMPARE(f.clean(f.plan()).trashed, 1);
        const QString root = f.path(QStringLiteral("a")), away = f.path(QStringLiteral("desconectado"));
        int lost = 0;
        QVERIFY(QDir().rename(root, away));
        QVERIFY_THROWS_EXCEPTION(Error, undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QVERIFY(QDir().mkdir(root)); // la carpeta en la que se monta
        QVERIFY_THROWS_EXCEPTION(Error, undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QVERIFY(QDir().rmdir(root) && QDir().rename(away, root));
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 0);
        QCOMPARE(f.files().size(), 2);

        const qint64 undone = f.store->lastUndone()->id;
        const auto redo
            = [&] { return cleanUp(*f.store, f.trash, f.readers, f.store->discardsToRedo(undone), nullptr, {}, undone); };
        QVERIFY(QDir().rename(root, away));
        QVERIFY_THROWS_EXCEPTION(Error, redo());
        QVERIFY(QDir().rename(away, root));
        QCOMPARE(redo().trashed, 1);
    }

    // El disco está ahora en otro sitio, y con él su papelera.
    void theDiskIsElsewhere()
    {
        Fixture f;
        f.add(QStringLiteral("Sur/a.epub"), "uno");
        f.add(QStringLiteral("b.epub"), "uno");
        QCOMPARE(f.clean(f.plan()).trashed, 1);
        QVERIFY(QDir().mkdir(f.path(QStringLiteral("otro"))));
        for (const QString &folder : { QStringLiteral("a"), QStringLiteral("papelera") })
            QVERIFY(QDir().rename(f.path(folder), f.path(QStringLiteral("otro/") + folder)));
        f.store->setCollectionRoot(f.collection.id, f.path(QStringLiteral("otro/a")));
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 0);
        QVERIFY(QFileInfo::exists(f.path(QStringLiteral("otro/a/b.epub"))));
        QVERIFY(QFileInfo::exists(f.path(QStringLiteral("otro/a/Sur/a.epub"))));
    }

    // Se quedó vacía y el usuario la quitó.
    void theFolderComesBackToo()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QStringLiteral("Sur/b.epub"), "uno");
        QCOMPARE(f.clean(f.plan()).trashed, 1);
        QVERIFY(QDir(f.path(QStringLiteral("a"))).rmdir(QStringLiteral("Sur")));
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 0);
        QVERIFY(f.exists(QStringLiteral("Sur/b.epub")));
    }

    // En la papelera, o en su sitio, hay otra cosa que se llama igual: ni se saca ni se da por recuperado.
    void onlyItsOwnFilesComeBack_data()
    {
        QTest::addColumn<bool>("inTrash");
        QTest::newRow("en la papelera") << true;
        QTest::newRow("en su sitio") << false;
    }

    void onlyItsOwnFilesComeBack()
    {
        QFETCH(bool, inTrash);
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        const qint64 gone = f.add(QStringLiteral("b.epub"), "uno");
        QCOMPARE(f.clean(f.plan()).trashed, 1);
        QVERIFY(QFile::remove(f.trash.folder + QStringLiteral("/1")));
        f.write(inTrash ? QStringLiteral("papelera/1") : QStringLiteral("a/b.epub"), "eso");
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 1);
        QCOMPARE(f.exists(QStringLiteral("b.epub")), !inTrash);
        QCOMPARE(QFileInfo::exists(f.trash.folder + QStringLiteral("/1")), inTrash);
        QCOMPARE(f.state(gone), QStringLiteral("desaparecido"));
    }

    // Si no se puede apuntar, vuelven; y de los que ya no pueden volver, se dice.
    void whenItCannotBeWrittenDown()
    {
        for (const bool withTrash : { true, false }) {
            Fixture f;
            f.trash.available = withTrash;
            for (int i = 0; i < 4; ++i)
                f.add(QStringLiteral("%1.epub").arg(i), "uno");
            const QList<Discard> plan = f.plan();
            f.store->scalar(QStringLiteral(
                "CREATE TRIGGER falla BEFORE INSERT ON historial BEGIN SELECT RAISE(ABORT, 'no se puede'); END"));
            const CleanupSummary summary = f.clean(plan);
            QVERIFY(summary.stop == Stop::Failed);
            QVERIFY(!summary.message.isEmpty());
            QCOMPARE(summary.trashed, 0);
            QCOMPARE(summary.deleted, withTrash ? 0 : 3);
            QCOMPARE(f.files().size(), withTrash ? 4 : 1);
            QVERIFY(!f.store->lastChange());
        }
    }

    // El programa muere a mitad: lo que ya se había quitado se apunta en cuanto se puede, y se deshace.
    void interruptedCleanupIsFinished()
    {
        Fixture f;
        for (int i = 0; i < 5; ++i)
            f.add(QStringLiteral("%1.epub").arg(i), "uno");
        struct Death { };
        f.trash.afterMoving = [&] {
            if (f.trash.moved == 3)
                throw Death();
        };
        const QList<Discard> plan = f.plan();
        QVERIFY_THROWS_EXCEPTION(Death, f.clean(plan));
        f.trash.afterMoving = {};
        QVERIFY(!f.store->lastChange());
        QCOMPARE(f.store->pendingDiscards().size(), 2);
        // Uno lo ha devuelto el usuario entretanto.
        QVERIFY(QFile::rename(f.trash.folder + QStringLiteral("/1"), f.path(QStringLiteral("a/%1.epub").arg(1))));
        const ScanSummary scanned = Scanner(*f.store, f.readers).scan(f.collection.id);
        QCOMPARE(scanned.finishedCleanup, 1);
        QCOMPARE(f.store->lastChange()->count, 1);
        QVERIFY(f.store->pendingDiscards().isEmpty());
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 0);
        QCOMPARE(f.files().size(), 4); // el que se quitó sin que diera tiempo a decirlo sigue en la papelera
        QCOMPARE(Scanner(*f.store, f.readers).scan(f.collection.id).finishedCleanup, 0);
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // Mientras se rehace, el usuario corrige un libro: ya no hay nada que rehacer, pero lo quitado se apunta.
    void correctingWhileRedoing()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QStringLiteral("b.epub"), "uno");
        f.add(QStringLiteral("c.epub"), "dos", QStringLiteral("Bahía"));
        const qint64 other = f.store->searchIds(QString(), SortOrder::Title).value(0);
        QCOMPARE(f.clean(f.plan()).trashed, 1);
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        const qint64 undone = f.store->lastUndone()->id;
        f.trash.afterMoving = [&] {
            BookEdit edit;
            edit.series = QStringLiteral("Mareas");
            QCOMPARE(Store::open(f.path(QStringLiteral("datos/c.sqlite")))->editBooks({ other }, edit), 1);
        };
        QCOMPARE(cleanUp(*f.store, f.trash, f.readers, f.store->discardsToRedo(undone), nullptr, {}, undone).trashed, 1);
        f.trash.afterMoving = {};
        QVERIFY(removesFiles(f.store->lastChange()->type));
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 0);
        QCOMPARE(f.files().size(), 3);
        QVERIFY(f.store->lastChange()->type == ChangeType::Edit);
        // Y al revés: si lo último es otra cosa, no se saca nada de la papelera.
        bool asked = false;
        QVERIFY(!f.store->undoDiscard(999, [&] {
            asked = true;
            return QSet<qint64>();
        }));
        QVERIFY(!asked);
    }

    // Vuelve uno y otro no: el que no vuelve era el corregido, y lo corregido se sigue viendo.
    void whatIsLostKeepsItsCorrections()
    {
        Fixture f;
        f.add(QStringLiteral("a.epub"), "el más grande de los tres");
        f.add(QStringLiteral("b.epub"), "el menor");
        f.add(QStringLiteral("c.epub"), "el mediano, digo");
        const auto workOf = [&](const QString &name) {
            return f.store->scalar(QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE f.ruta = ?"),
                { name }).toLongLong();
        };
        BookEdit edit;
        edit.series = QStringLiteral("Mareas");
        QCOMPARE(f.store->editBooks({ workOf(QStringLiteral("c.epub")) }, edit), 1);
        CleanupRules largest;
        largest.sameFormat = KeepFirst::Largest;
        QCOMPARE(f.clean(f.plan(largest)).trashed, 2);
        const QList<DiscardedFile> files = f.store->discardedIn(f.store->lastChange()->id);
        for (const DiscardedFile &file : files) {
            if (file.path.endsWith(QStringLiteral("c.epub")))
                QVERIFY(QFile::remove(file.trashed));
        }
        int lost = 0;
        QVERIFY(undoCleanup(*f.store, f.trash, f.store->lastChange()->id, lost));
        QCOMPARE(lost, 1);
        QCOMPARE(f.visible(), 2); // b, por su lado
        QCOMPARE(f.store->book(workOf(QStringLiteral("a.epub")))->series, QStringLiteral("Mareas"));
        QVERIFY(workOf(QStringLiteral("a.epub")) != workOf(QStringLiteral("b.epub")));
        QVERIFY(f.store->integrityProblems().isEmpty());
    }

    // El que ha hecho el programa a partir de otro no gana nunca al original, ni por la portada, que puede ser inventada.
    void theConvertedGoesFirst()
    {
        RepeatedFile original = file(1, epub, 100, false, 5), converted = file(2, epub, 900, true, 6);
        converted.converted = true;
        for (const KeepFirst first : { KeepFirst::WithCover, KeepFirst::Largest }) {
            CleanupRules rules;
            rules.sameFormat = first;
            QCOMPARE(text(planCleanup({ {}, { original, converted } }, rules)), QStringList { "2<1" });
        }
        converted.hash = original.hash;
        converted.size = original.size;
        converted.principal = true;
        QCOMPARE(text(planCleanup({ {}, { original, converted } }, {})), QStringList { "2<1" });
    }

    // Dos que no son el mismo no acaban juntos porque los dos se parezcan a un tercero.
    void rejectedPairsStayApart()
    {
        Fixture f;
        const qint64 a = f.add(QStringLiteral("a.epub"), "uno"), b = f.add(QStringLiteral("b.epub"), "dos"),
                     c = f.add(QStringLiteral("c.epub"), "tres");
        const auto workOf = [&](qint64 id) {
            return f.store->scalar(QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE f.id = ?"),
                { id }).toLongLong();
        };
        const QList<QList<qint64>> groups { { workOf(a), workOf(b) }, { workOf(a), workOf(c) } };
        QCOMPARE(repeatedBooks(*f.store, f.trash, groups).value(0).files.size(), 3);
        QCOMPARE(f.store->rejectGroups({ { workOf(b), workOf(c) } }), 1);
        const QList<RepeatedBook> books = repeatedBooks(*f.store, f.trash, groups);
        QCOMPARE(books.size(), 1);
        QCOMPARE(books.first().files.size(), 2);
        QCOMPARE(books.first().files.last().id, b);
    }

    // Un enlace no es otra copia: ni se propone quitarlo ni vale para quedarse en su lugar.
    void linksAreNotCopies()
    {
#ifdef Q_OS_WIN
        QSKIP("Solo en Linux.");
#else
        Fixture f;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QStringLiteral("b.epub"), "uno");
        QVERIFY(QFile::rename(f.path(QStringLiteral("a/a.epub")), f.path(QStringLiteral("a/z.epub"))));
        QVERIFY(QFile::link(f.path(QStringLiteral("a/z.epub")), f.path(QStringLiteral("a/a.epub"))));
        Scanner(*f.store, f.readers).scan(f.collection.id);
        QCOMPARE(f.store->repeatedBooks().value(0).files.size(), 3);
        // Sin el fichero al que lleva, el enlace no serviría: quedan una copia y nada con qué compararla.
        QVERIFY(f.plan().isEmpty());
        f.add(QStringLiteral("c.epub"), "uno");
        f.add(QStringLiteral("d.epub"), "uno");
        QCOMPARE(repeatedBooks(*f.store, f.trash).value(0).files.size(), 3);
        QCOMPARE(f.clean(f.plan()).trashed, 2);
        QVERIFY(f.plan().isEmpty());
        QCOMPARE(f.files().size(), 3);
        QVERIFY(QFile::exists(f.path(QStringLiteral("a/a.epub")))); // lleva a algún sitio
#endif
    }

    // Sin papelera se aparta antes con otro nombre, que tiene que caber.
    void longNamesCanGo()
    {
        Fixture f;
        f.trash.available = false;
        f.add(QStringLiteral("a.epub"), "uno");
        f.add(QString(245, QLatin1Char('b')) + QStringLiteral(".epub"), "uno");
        QCOMPARE(f.clean(f.plan()).deleted, 1);
        QCOMPARE(f.files(), QStringList { QStringLiteral("a.epub") });
    }

    // La de verdad, en una carpeta de prueba. Solo si está en el disco de la carpeta personal: en otro, la papelera
    // es la de ese disco.
    void systemTrashGivesItBack()
    {
#ifdef Q_OS_LINUX
        QTemporaryDir dir(QCoreApplication::applicationDirPath() + QStringLiteral("/papelera-XXXXXX"));
        if (QStorageInfo(dir.path()) != QStorageInfo(QDir::homePath()))
            QSKIP("La carpeta de las pruebas no está en el disco de la personal.");
        const QByteArray before = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.path()));
        const auto restoreHome
            = qScopeGuard([&] { before.isNull() ? qunsetenv("XDG_DATA_HOME") : qputenv("XDG_DATA_HOME", before); });

        const std::shared_ptr<Trash> trash = systemTrash();
        const QString path = dir.filePath(QStringLiteral("El faro ñ %20.epub"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write("uno") == 3);
        file.close();
        const QDateTime date = QFileInfo(path).lastModified();
        QVERIFY(trash->isAvailable(path));
        const std::optional<QString> trashed = trash->move(path);
        QVERIFY(trashed && trashed->startsWith(dir.path()));
        QVERIFY(!QFileInfo::exists(path) && QFileInfo::exists(*trashed));
        QCOMPARE(QDir(dir.filePath(QStringLiteral("Trash/info"))).entryList(QDir::Files).size(), 1);
        QVERIFY(trash->restore(*trashed, path));
        QCOMPARE(QFileInfo(path).lastModified(), date);
        QVERIFY(QDir(dir.filePath(QStringLiteral("Trash/info"))).entryList(QDir::Files).isEmpty());
        QVERIFY(!trash->move(dir.filePath(QStringLiteral("no está.epub"))));
#else
        QSKIP("En Windows iría a la papelera de quien pase las pruebas.");
#endif
    }
};

QTEST_GUILESS_MAIN(TestCleanup)
#include "tst_cleanup.moc"
