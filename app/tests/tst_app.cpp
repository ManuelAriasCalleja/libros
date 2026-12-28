// La ventana, sin pantalla: lo que ve y hace quien la usa.

#include "../../modules/core/tests/TimeLimit.hpp"
#include "AuthorsDialog.hpp"
#include "BackupsDialog.hpp"
#include "CalibreHelp.hpp"
#include "CleanupDialog.hpp"
#include "ConvertDialog.hpp"
#include "CopyDialog.hpp"
#include "CoverDelegate.hpp"
#include "DesktopEntries.hpp"
#include "DuplicatesDialog.hpp"
#include "EditDialog.hpp"
#include "EpubBuilder.hpp"
#include "IssuesDialog.hpp"
#include "Languages.hpp"
#include "MainWindow.hpp"
#include "PreferencesDialog.hpp"
#include "SelectedRows.hpp"
#include "Session.hpp"
#include "SignalRecorder.hpp"

#include "libros/Migrations.hpp"
#include "libros/formats/Formats.hpp"

#include <QAction>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDir>
#include <QDialog>
#include <QDirIterator>
#include <QFile>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMenuBar>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSlider>
#include <QStandardItemModel>
#include <QStyleOptionViewItem>
#include <QTemporaryDir>
#include <QTest>
#include <QMap>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QRegularExpression>
#include <QSet>
#include <QTranslator>
#include <QToolButton>
#include <QTimer>
#include <QWheelEvent>
#include <QXmlStreamReader>

#include <functional>

using namespace libros;
using namespace libros::test;

namespace {

struct FakeOpener : Opener {
    QStringList opened;
    QStringList formats; // y con qué programa, si lo ha elegido el usuario
    QStringList with;
    QStringList shown;
    QMap<QString, QList<Viewer>> installed;
    bool works = true;
    bool open(const QString &path, const QString &format, const QString &viewer) override
    {
        opened << path;
        formats << format;
        with << viewer;
        return works;
    }
    QMap<QString, QList<Viewer>> viewers(const QStringList &wanted) override
    {
        QMap<QString, QList<Viewer>> found;
        for (const QString &format : wanted)
            found.insert(format, installed.value(format));
        return found;
    }
    bool showInFolder(const QString &path) override
    {
        shown << path;
        return works;
    }
};

// Una carpeta que hace de papelera: las pruebas no usan la de verdad.
struct FakeTrash : Trash {
    QString folder;
    bool available = true;
    int moved = 0;
    bool isAvailable(const QString &) override { return available; }
    std::optional<QString> move(const QString &path) override
    {
        QDir().mkpath(folder);
        const QString target = QStringLiteral("%1/%2").arg(folder).arg(++moved);
        return QFile::rename(path, target) ? std::optional(target) : std::nullopt;
    }
    bool restore(const QString &trashed, const QString &path) override { return QFile::rename(trashed, path); }
};

// Que se cumpla y se siga cumpliendo. Al cambiar de tamaño, Qt recoloca la lista de portadas 100 ms después, y entre
// eso y volver al sitio hay un instante en que no está: mirar una sola vez, tras un rato fijo, puede caer justo ahí.
bool settles(const std::function<bool()> &condition)
{
    QElapsedTimer since;
    return QTest::qWaitFor(
        [&] {
            if (!condition())
                since.invalidate();
            else if (!since.isValid())
                since.start();
            return since.isValid() && since.elapsed() >= 200;
        },
        15000);
}

struct Fixture {
    QTemporaryDir dir;
    std::shared_ptr<ReaderRegistry> readers = std::make_shared<ReaderRegistry>();
    std::unique_ptr<covers::CoverLoader> covers;
    std::unique_ptr<Library> library;
    std::unique_ptr<Settings> settings;
    FakeOpener opener;
    std::shared_ptr<FakeTrash> trash = std::make_shared<FakeTrash>();
    std::unique_ptr<MainWindow> window;
    QStringList errors;
    QStringList questions;
    bool answer = true;
    QString folder;
    QList<Volume> volumes; // los eReaders conectados
    std::optional<Converter> converter; // el Calibre instalado
    QFont font = QApplication::font(); // la ventana cambia la de todo el programa: la siguiente prueba, con la de antes

    Fixture()
    {
        formats::registerAllFormats(*readers);
        QDir(dir.path()).mkpath(QStringLiteral("libros"));
        folder = path(QStringLiteral("libros"));
    }

    ~Fixture()
    {
        window.reset();
        library.reset();
        covers.reset();
        QApplication::setFont(font);
    }

    void start()
    {
        window.reset();
        library.reset();
        covers = std::make_unique<covers::CoverLoader>(path(QStringLiteral("cache")), readers);
        library = std::make_unique<Library>(path(QStringLiteral("datos/c.sqlite")), readers);
        // Nunca los de verdad: las pruebas no escriben en lo que haya conectado.
        library->listVolumes = [this] { return volumes; };
        trash->folder = path(QStringLiteral("papelera"));
        library->trash = trash;
        library->findConverter = [this] { return converter; };
        settings = std::make_unique<Settings>(path(QStringLiteral("ajustes.ini")));
        // Ni en los documentos de quien pasa las pruebas.
        if (settings->conversionFolder().isEmpty())
            settings->setConversionFolder(path(QStringLiteral("Libros convertidos")));
        window = std::make_unique<MainWindow>(*library, *covers, *settings, opener);
        window->askFolder = [this] { return folder; };
        window->showError = [this](const QString &text) { errors << text; };
        window->askConfirmation = [this](const QString &text, const QString &) {
            questions << text;
            return answer;
        };
        window->resize(1100, 700);
        window->show();
        window->start();
    }

    // Cierra y estropea el catálogo. También el diario: si dos conexiones se cierran a la vez puede
    // quedarse ahí, y entonces SQLite lo recupera todo de él.
    void damageCatalog()
    {
        window.reset();
        library.reset();
        write(QStringLiteral("datos/c.sqlite"), QByteArray(20000, 'z'));
        QFile::remove(path(QStringLiteral("datos/c.sqlite-wal")));
        QFile::remove(path(QStringLiteral("datos/c.sqlite-shm")));
    }

    // Arranca con una colección ya escaneada.
    void startWithBooks(int expected)
    {
        start();
        QTRY_VERIFY_WITH_TIMEOUT(window->isWelcomeShown(), 15000);
        QTest::mouseClick(window->welcomeButton(), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(window->model()->rowCount(), expected, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!library->isScanning(), 15000);
        // El panel se llena varias veces durante el escaneo: se espera a la definitiva.
        QTRY_COMPARE_WITH_TIMEOUT(window->filters()->tree()->topLevelItemCount(), 2, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(
            window->filters()->tree()->topLevelItem(1)->text(1), QLocale().toString(expected), 15000);
    }

    QString path(const QString &relative) const { return dir.filePath(relative); }

    void write(const QString &relative, const QByteArray &data) const
    {
        QDir().mkpath(QFileInfo(path(relative)).absolutePath());
        QFile f(path(relative));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }

    void book(const QString &file, const QString &title, const QString &author) const
    {
        write(QStringLiteral("libros/") + file, simpleEpub(title, author));
    }

    // Conecta un eReader, que es una carpeta con las de su marca.
    void connectReader(const QStringList &folders, const QString &label)
    {
        QDir(dir.path()).mkpath(label);
        for (const QString &name : folders)
            QDir(dir.path()).mkpath(label + QLatin1Char('/') + name);
        volumes.append({ path(label), label, true, false, 5'000'000'000 });
    }

    void threeBooks() const
    {
        book(QStringLiteral("Norte/uno.epub"), QStringLiteral("El faro"), QStringLiteral("Julio Ferrán"));
        book(QStringLiteral("Norte/dos.epub"), QStringLiteral("La goleta"), QStringLiteral("Julio Ferrán"));
        book(QStringLiteral("Sur/tres.epub"), QStringLiteral("Albatros"), QStringLiteral("Eva Nadal"));
    }

    QStringList titles() const
    {
        QStringList out;
        for (int i = 0; i < window->model()->rowCount(); ++i)
            out << window->model()->index(i, BookModel::TitleColumn).data().toString();
        return out;
    }

    QAction *action(const QString &text) const
    {
        const QList<QAction *> actions = window->findChildren<QAction *>();
        for (QAction *a : actions) {
            if (QString(a->text()).remove(QLatin1Char('&')) == text)
                return a;
        }
        return nullptr;
    }

    // Elige filas como lo haría el usuario con Control.
    void select(const QList<int> &rows) const
    {
        QItemSelectionModel *selection = window->coverList()->selectionModel();
        selection->clear();
        for (const int row : rows)
            selection->setCurrentIndex(
                window->model()->index(row, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
    }

    void chooseRow(int row, const QString &title) const
    {
        select({ row });
        QTRY_COMPARE_WITH_TIMEOUT(window->panel()->titleText(), title, 15000);
    }

    // El diálogo que acaba de abrirse.
    template<typename Dialog>
    Dialog *dialog() const
    {
        Dialog *found = nullptr;
        (void)QTest::qWaitFor(
            [&] {
                const QList<Dialog *> all = window->findChildren<Dialog *>();
                for (Dialog *d : all) {
                    if (d->isVisible())
                        found = d;
                }
                return found != nullptr;
            },
            15000);
        return found;
    }

    QString undoText() const
    {
        QAction *undo = nullptr;
        const QList<QAction *> actions = window->findChildren<QAction *>();
        for (QAction *a : actions) {
            if (QString(a->text()).remove(QLatin1Char('&')).startsWith(QStringLiteral("Deshacer")))
                undo = a;
        }
        return undo && undo->isEnabled() ? undo->text() : QString();
    }

    void undo() const
    {
        const QList<QAction *> actions = window->findChildren<QAction *>();
        for (QAction *a : actions) {
            if (QString(a->text()).remove(QLatin1Char('&')).startsWith(QStringLiteral("Deshacer")))
                a->trigger();
        }
    }

    void clickLink(const QString &href) const
    {
        const QList<QLabel *> labels = window->panel()->findChildren<QLabel *>();
        for (QLabel *label : labels) {
            if (label->text().contains(QStringLiteral("href=\"") + href)) {
                emit label->linkActivated(href + QStringLiteral(":0"));
                return;
            }
        }
        QFAIL("no está el enlace");
    }

    QMap<QString, QString> snapshot() const
    {
        QMap<QString, QString> out;
        QDirIterator it(path(QStringLiteral("libros")), QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot,
            QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            out.insert(it.filePath(),
                QStringLiteral("%1 %2").arg(it.fileInfo().size()).arg(
                    it.fileInfo().lastModified().toMSecsSinceEpoch()));
        }
        return out;
    }
};

// Un escritorio de Linux inventado: sus lanzadores y sus listas de programas predeterminados.
struct Desktop {
    QTemporaryDir dir;

    void write(const QString &file, const QByteArray &data) const
    {
        QDir().mkpath(QFileInfo(dir.filePath(file)).absolutePath());
        QFile f(dir.filePath(file));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(data);
    }

    QString program(const QString &name) const
    {
#ifdef Q_OS_WIN
        return dir.filePath(QStringLiteral("bin/%1.exe").arg(name));
#else
        return dir.filePath(QStringLiteral("bin/") + name);
#endif
    }

    // Un lanzador y su programa, que tiene que existir y poderse ejecutar; no se ejecuta.
    void add(const QString &id, const QByteArray &title, const QByteArray &name, const QByteArray &types,
        const QByteArray &categories, const QByteArray &arguments = "%U", const QByteArray &more = {},
        const QString &folder = QStringLiteral("sistema"))
    {
        const QString file = this->program(QString::fromUtf8(name));
        QDir().mkpath(QFileInfo(file).absolutePath());
        if (!QFile::exists(file)) {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("MZ");
            f.close();
            QVERIFY(QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        }
        write(folder + QStringLiteral("/applications/") + id,
            "# un comentario\n[Desktop Entry]\nType=Application\nName=" + title + "\nExec=\"" + file.toUtf8() + "\" "
                + arguments + "\nMimeType=" + types + "\nCategories=" + categories + "\n" + more
                + "\n[Desktop Action otra]\nName=Otra cosa\nExec=otra\n");
    }

    DesktopEntries entries(const QString &locale = QStringLiteral("es_ES")) const
    {
        return DesktopEntries({ { dir.filePath(QStringLiteral("usuario/mimeapps.list")) },
            { dir.filePath(QStringLiteral("sistema/applications/mimeapps.list")) },
            { dir.filePath(QStringLiteral("usuario/applications")), dir.filePath(QStringLiteral("sistema/applications")) },
            locale });
    }

    // Los que se ofrecen para un formato, por su nombre.
    QStringList names(const QString &format) const
    {
        QStringList out;
        for (const Viewer &viewer : rankViewers(format, entries().viewers(format)))
            out << viewer.name;
        return out;
    }
};

const QByteArray epubType = "application/epub+zip;";

} // namespace

#define TRY_TITLES(...) QTRY_COMPARE_WITH_TIMEOUT(f.titles(), (QStringList { __VA_ARGS__ }), 15000)

class TestApp : public QObject {
    Q_OBJECT

private:
    const QString faro = QStringLiteral("El faro");
    const QString goleta = QStringLiteral("La goleta");
    const QString albatros = QStringLiteral("Albatros");

    static void ctrlClick(QListView *list, const QModelIndex &index)
    {
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::ControlModifier, list->visualRect(index).center());
    }

    static BookView bookOf(Fixture &f, qint64 id)
    {
        auto store = Store::open(f.path(QStringLiteral("datos/c.sqlite")));
        return store->book(id).value_or(BookView());
    }

private slots:
    // I-1: una sola pantalla con un botón.
    void firstStartHasOneButton()
    {
        Fixture f;
        f.start();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->isWelcomeShown(), 15000);
        int visible = 0;
        const QList<QAbstractButton *> buttons = f.window->findChildren<QAbstractButton *>();
        for (const QAbstractButton *b : buttons)
            visible += b->isVisible() ? 1 : 0;
        QCOMPARE(visible, 1);
        QVERIFY(!f.window->menuBar()->isVisible());
        QVERIFY(f.window->welcomeButton()->hasFocus() || !f.window->isActiveWindow());
    }

    void cancellingTheFolderChangesNothing()
    {
        Fixture f;
        f.start();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->isWelcomeShown(), 15000);
        f.folder.clear();
        QTest::mouseClick(f.window->welcomeButton(), Qt::LeftButton);
        QTest::qWait(100);
        QVERIFY(f.window->isWelcomeShown());
        QCOMPARE(f.errors.size(), 0);
    }

    void addingAFolderShowsItsBooks()
    {
        Fixture f;
        f.threeBooks();
        const auto before = f.snapshot();
        f.startWithBooks(3);
        TRY_TITLES(albatros, faro, goleta);
        QVERIFY(f.window->menuBar()->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(f.window->scanBar()->messageText().contains(QStringLiteral("3")), 15000);
        QCOMPARE(f.snapshot(), before); // I-6, E-11
        QCOMPARE(f.errors.size(), 0);
    }

    void secondStartScansByItself()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window.reset();
        f.library.reset();
        f.book(QStringLiteral("Sur/cuatro.epub"), QStringLiteral("Bitácora"), QStringLiteral("Eva Nadal"));
        f.start();
        QTRY_VERIFY_WITH_TIMEOUT(!f.window->isWelcomeShown() && f.window->model()->rowCount() > 0, 15000);
        TRY_TITLES(albatros, QStringLiteral("Bitácora"), faro, goleta);
    }

    void searchWhileTyping()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("ferran gol"));
        TRY_TITLES(goleta);
        f.window->searchBox()->clear();
        TRY_TITLES(albatros, faro, goleta);
    }

    void emptyResultOffersAWayOut()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("no existe"));
        QTRY_VERIFY_WITH_TIMEOUT(f.window->isEmptyResultShown(), 15000);
        const QList<QPushButton *> buttons = f.window->findChildren<QPushButton *>();
        for (QPushButton *b : buttons) {
            if (b->text() == QStringLiteral("Ver todos los libros"))
                b->click();
        }
        TRY_TITLES(albatros, faro, goleta);
        QVERIFY(!f.window->isEmptyResultShown());
    }

    void choosingABookShowsItsCard()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window->coverList()->setCurrentIndex(f.window->model()->index(1, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), faro, 15000);
        QVERIFY(f.window->panel()->openButton()->isEnabled());
        QTest::mouseClick(f.window->panel()->openButton(), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(f.opener.opened.size(), 1, 15000);
        QVERIFY(f.opener.opened.first().endsWith(QStringLiteral("/libros/Norte/uno.epub")));
        QTest::mouseClick(f.window->panel()->folderButton(), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(f.opener.shown.size(), 1, 15000);
        QCOMPARE(f.errors.size(), 0);
    }

    // I-8: todo el camino con el teclado.
    void withTheKeyboardOnly()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("ferran"));
        TRY_TITLES(faro, goleta);
        QTest::keyClick(f.window->searchBox(), Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), faro, 15000);
        QTest::keyClick(f.window->coverList(), Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), goleta, 15000);
        QTest::keyClick(f.window->coverList(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(f.opener.opened.size(), 1, 15000);
        QVERIFY(f.opener.opened.first().endsWith(QStringLiteral("dos.epub")));
        QTest::keyClick(f.window->searchBox(), Qt::Key_Escape);
        TRY_TITLES(albatros, faro, goleta);
        // El libro elegido sigue elegido al volver a verlos todos.
        QCOMPARE(f.window->panel()->titleText(), goleta);
    }

    void noProgramToOpenIt()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.opener.works = false;
        f.window->coverList()->setCurrentIndex(f.window->model()->index(0, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), albatros, 15000);
        f.window->panel()->openButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(f.errors.size(), 1, 15000);
        QVERIFY(f.errors.first().contains(QStringLiteral("programa")));
    }

    void missingFileIsExplained()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window->coverList()->setCurrentIndex(f.window->model()->index(0, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), albatros, 15000);
        QVERIFY(QFile::remove(f.path(QStringLiteral("libros/Sur/tres.epub"))));
        f.window->panel()->openButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(f.errors.size(), 1, 15000);
        QVERIFY(!f.errors.first().contains(f.dir.path())); // I-5
        QCOMPARE(f.opener.opened.size(), 0);
    }

    void sorting()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window->orderBox()->setCurrentIndex(1); // autor
        TRY_TITLES(faro, goleta, albatros);
        // También pulsando en la cabecera de la lista.
        f.window->setCoverView(false);
        emit f.window->table()->horizontalHeader()->sectionClicked(BookModel::TitleColumn);
        TRY_TITLES(albatros, faro, goleta);
        QCOMPARE(f.window->orderBox()->currentIndex(), 0);
    }

    void filterByCollectionFolder()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QTreeWidget *tree = f.window->filters()->tree();
        QTreeWidgetItem *collection = tree->topLevelItem(1);
        QCOMPARE(collection->childCount(), 2);
        QVERIFY(collection->isExpanded());
        tree->setCurrentItem(collection->child(0));
        TRY_TITLES(faro, goleta);
        tree->setCurrentItem(tree->topLevelItem(0));
        TRY_TITLES(albatros, faro, goleta);
    }

    void filterByFormat()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Nadal, Eva - Mapa.pdf"), "%PDF-1.4");
        f.startWithBooks(4);
        QComboBox *box = f.window->filters()->formatBox();
        QTRY_VERIFY_WITH_TIMEOUT(box->findData(QStringLiteral("pdf")) > 0, 15000);
        box->setCurrentIndex(box->findData(QStringLiteral("pdf")));
        TRY_TITLES(QStringLiteral("Mapa"));
        f.window->filters()->clear();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 4, 15000);
    }

    void otherBooksOfTheAuthor()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("goleta"));
        TRY_TITLES(goleta);
        f.window->coverList()->setCurrentIndex(f.window->model()->index(0, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), goleta, 15000);
        const QList<QLabel *> labels = f.window->panel()->findChildren<QLabel *>();
        for (QLabel *label : labels) {
            if (label->text().contains(QStringLiteral("href=\"autor:")))
                emit label->linkActivated(label->text().section(QLatin1Char('"'), 1, 1));
        }
        TRY_TITLES(faro, goleta);
        QVERIFY(f.window->searchBox()->text().isEmpty());
        f.window->filters()->clear();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
    }

    // Lo que traen los libros se enseña tal cual: no se interpreta como HTML.
    void bookDataIsNotInterpreted()
    {
        Fixture f;
        f.book(QStringLiteral("x.epub"), QStringLiteral("<b>Ojo</b> & <img src=x>"), QStringLiteral("<i>Eva</i>"));
        f.startWithBooks(1);
        f.window->coverList()->setCurrentIndex(f.window->model()->index(0, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), QStringLiteral("<b>Ojo</b> & <img src=x>"), 15000);
        const QList<QLabel *> labels = f.window->panel()->findChildren<QLabel *>();
        for (const QLabel *label : labels) {
            if (label->textFormat() == Qt::RichText)
                QVERIFY2(!label->text().contains(QStringLiteral("<i>Eva")), qPrintable(label->text()));
        }
    }

    void removingACollectionAsksAndTouchesNothing()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const auto before = f.snapshot();
        f.answer = false;
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QCOMPARE(f.questions.size(), 1);
        QVERIFY(f.questions.first().contains(QStringLiteral("no se borran"))); // I-6
        QTest::qWait(100);
        QCOMPARE(f.window->model()->rowCount(), 3);
        f.answer = true;
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->isWelcomeShown(), 15000);
        QCOMPARE(f.snapshot(), before);
    }

    void movingACollection()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QVERIFY(QDir().rename(f.path(QStringLiteral("libros")), f.path(QStringLiteral("disco nuevo"))));
        f.folder = f.path(QStringLiteral("disco nuevo"));
        // Hasta que el sitio nuevo no está guardado, el libro sigue en el de antes, y no se abre.
        const SignalRecorder moved(f.library.get(), &Library::collectionsChanged);
        f.action(QStringLiteral("Cambiar de sitio la colección…"))->trigger();
        QVERIFY(moved.wait());
        QTRY_VERIFY_WITH_TIMEOUT(!f.library->isScanning(), 10000);
        f.window->coverList()->setCurrentIndex(f.window->model()->index(0, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), albatros, 15000);
        f.window->panel()->openButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(f.opener.opened.size(), 1, 15000);
        QVERIFY(f.opener.opened.first().contains(QStringLiteral("disco nuevo")));
    }

    void unavailableCollectionKeepsItsBooks()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QVERIFY(QDir().rename(f.path(QStringLiteral("libros")), f.path(QStringLiteral("desconectado"))));
        f.action(QStringLiteral("Actualizar"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(
            f.window->filters()->tree()->topLevelItem(1)->text(0).contains(QStringLiteral("no disponible")), 10000);
        QCOMPARE(f.window->model()->rowCount(), 3);
        QVERIFY(QDir().rename(f.path(QStringLiteral("desconectado")), f.path(QStringLiteral("libros"))));
        f.action(QStringLiteral("Actualizar"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(
            !f.window->filters()->tree()->topLevelItem(1)->text(0).contains(QStringLiteral("no disponible")), 10000);
        // Ha desaparecido uno y hay otro nuevo: la lista se pone al día y conserva lo elegido.
        f.window->coverList()->setCurrentIndex(f.window->model()->index(1, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), faro, 15000);
        QVERIFY(QFile::remove(f.path(QStringLiteral("libros/Sur/tres.epub"))));
        f.book(QStringLiteral("Sur/nuevo.epub"), QStringLiteral("Mareas"), QStringLiteral("Eva Nadal"));
        f.action(QStringLiteral("Actualizar"))->trigger();
        TRY_TITLES(faro, goleta, QStringLiteral("Mareas"));
        QCOMPARE(f.window->panel()->titleText(), faro);
        QCOMPARE(f.window->currentWork(), f.window->model()->workId(0));
    }

    void unreadableBooksAreListed()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Sur/roto.epub"), "PK\x03\x04" + QByteArray(100, 'x'));
        f.startWithBooks(4);
        QLabel *link = nullptr;
        const QList<QLabel *> labels = f.window->scanBar()->findChildren<QLabel *>();
        for (QLabel *label : labels) {
            if (label->text().contains(QStringLiteral("Ver lista")))
                link = label;
        }
        QVERIFY(link);
        QTRY_VERIFY_WITH_TIMEOUT(link->isVisible(), 15000);
        emit link->linkActivated(QStringLiteral("lista"));
        QTRY_VERIFY_WITH_TIMEOUT(f.window->findChild<IssuesDialog *>(), 15000);
        auto *dialog = f.window->findChild<IssuesDialog *>();
        QCOMPARE(dialog->model()->rowCount(), 1);
        QCOMPARE(dialog->model()->index(0, 0).data().toString(), QStringLiteral("roto.epub"));
        QCOMPARE(dialog->model()->index(0, 2).data().toString(), QStringLiteral("Sur"));
        // Se puede ver dónde está.
        dialog->table()->selectRow(0);
        for (QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->text() == QStringLiteral("&Mostrar en carpeta"))
                button->click();
        }
        QTRY_COMPARE(f.opener.shown, QStringList { f.path(QStringLiteral("libros/Sur/roto.epub")) });
        dialog->close();
    }

    // Con decenas de miles de problemas, abrir la lista no para la ventana (NF-7).
    void manyIssuesOpenAtOnce()
    {
        Fixture f;
        f.start();
        QList<Issue> issues(50000);
        for (qsizetype i = 0; i < issues.size(); ++i) {
            issues[i].path = QStringLiteral("Carpeta/libro.epub");
            issues[i].fileId = i + 1;
            issues[i].removable = true;
        }
        QElapsedTimer timer;
        timer.start();
        IssuesDialog dialog(*f.library, issues);
        dialog.show();
        QTest::qWait(1);
        QVERIFY2(timer.elapsed() < allowed(300), qPrintable(QString::number(timer.elapsed())));
        // Ni marcarlos todos.
        timer.start();
        dialog.typeBox(IssueType::Corrupt)->click();
        QTest::qWait(1);
        QVERIFY2(timer.elapsed() < allowed(300), qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(dialog.model()->discards().size(), issues.size());
    }

    // Por el problema o de uno en uno; los que no se pueden quitar no llevan casilla, y los de Calibre van aparte.
    void issuesAreChosenByProblem()
    {
        Fixture f;
        f.start();
        QList<Issue> issues;
        const auto add = [&](IssueType type, bool external = false) {
            Issue issue;
            issue.type = type;
            issue.fileId = issues.size() + 1;
            issue.path = QStringLiteral("Sur/%1.epub").arg(issues.size() + 1);
            issue.size = 1024;
            issue.removable = isBookFault(type);
            issue.external = external;
            issues.append(issue);
        };
        add(IssueType::Corrupt);
        add(IssueType::Corrupt);
        add(IssueType::Corrupt, true);
        add(IssueType::Protected);
        add(IssueType::NoPermission);
        IssuesDialog dialog(*f.library, issues);
        IssuesModel *model = dialog.model();
        QCheckBox *corrupt = dialog.typeBox(IssueType::Corrupt);
        QCheckBox *locked = dialog.typeBox(IssueType::Protected);
        QVERIFY(corrupt && locked);
        QVERIFY(!dialog.typeBox(IssueType::NoPermission) && !dialog.typeBox(IssueType::Empty));
        const auto files = [&] {
            QList<qint64> out;
            const QList<Discard> discards = model->discards();
            for (const Discard &discard : discards)
                out << discard.file;
            return out;
        };
        const auto check = [&](int row, Qt::CheckState state) {
            return model->setData(model->index(row, 0), state, Qt::CheckStateRole);
        };
        // De entrada, nada marcado.
        QVERIFY(files().isEmpty() && !dialog.removeButton()->isEnabled());
        QVERIFY(corrupt->text().endsWith(QStringLiteral("(2)")));
        QVERIFY(dialog.noteText().contains(QStringLiteral("protegidos")));
        QVERIFY(dialog.noteText().contains(QStringLiteral("un permiso")));

        corrupt->click();
        QCOMPARE(files(), (QList<qint64> { 1, 2 }));
        QVERIFY(dialog.removeButton()->isEnabled());
        QVERIFY(check(0, Qt::Unchecked));
        QCOMPARE(corrupt->checkState(), Qt::PartiallyChecked);
        corrupt->click();
        QCOMPARE(corrupt->checkState(), Qt::Checked);
        QCOMPARE(files(), (QList<qint64> { 1, 2 }));

        // Sin casilla.
        QVERIFY(!check(2, Qt::Checked) && !check(4, Qt::Checked));
        QVERIFY(!model->index(4, 0).data(Qt::CheckStateRole).isValid());
        // Estaban todos los estropeados: los de Calibre también, y al revés.
        dialog.externalBox()->click();
        QCOMPARE(files(), (QList<qint64> { 1, 2, 3 }));
        QVERIFY(corrupt->text().endsWith(QStringLiteral("(3)")));
        dialog.externalBox()->click();
        QCOMPARE(files(), (QList<qint64> { 1, 2 }));
        QCOMPARE(corrupt->checkState(), Qt::Checked);
        corrupt->click();
        QVERIFY(files().isEmpty());
        QVERIFY(check(3, Qt::Checked));
        QCOMPARE(locked->checkState(), Qt::Checked);
        QCOMPARE(files(), QList<qint64> { 4 });
        QVERIFY(model->discards().first().issue == IssueType::Protected);
    }

    // De la lista a la papelera, y vuelta: solo los del problema elegido.
    void booksWithProblemsGoToTheTrash()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Sur/roto.epub"), "PK\x03\x04" + QByteArray(100, 'x'));
        f.write(QStringLiteral("libros/Sur/otro.epub"), "PK\x03\x04" + QByteArray(200, 'y'));
        f.write(QStringLiteral("libros/Sur/vacío.epub"), {});
        f.startWithBooks(6);
        const auto before = f.snapshot();
        const auto open = [&] {
            emit f.window->scanBar()->issuesRequested();
            return f.dialog<IssuesDialog>();
        };
        auto *dialog = open();
        QVERIFY(dialog);
        QCOMPARE(dialog->model()->rowCount(), 3);
        dialog->typeBox(IssueType::Corrupt)->click();

        f.answer = false;
        dialog->removeButton()->click();
        QCOMPARE(f.questions.size(), 1);
        QVERIFY2(f.questions.first().contains(QStringLiteral("2 fichero(s) a la papelera")), qPrintable(f.questions.first()));
        QVERIFY(f.questions.first().contains(QStringLiteral("El fichero está estropeado: 2")));
        QCOMPARE(f.snapshot(), before);
        f.answer = true;
        dialog->removeButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog->isFinished(), 15000);
        QVERIFY2(dialog->text().contains(QStringLiteral("mandado 2 fichero")), qPrintable(dialog->text()));
        QVERIFY(dialog->keptList()->isHidden() && !dialog->table()->isVisible());
        dialog->reject();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 4, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(f.undoText().contains(QStringLiteral("con algún problema")), 15000);
        QCOMPARE(f.trash->moved, 2);
        QCOMPARE(f.snapshot().size(), before.size() - 2);

        f.undo();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 6, 15000);
        auto after = f.snapshot();
        after.insert(f.path(QStringLiteral("libros/Sur")), before.value(f.path(QStringLiteral("libros/Sur"))));
        QCOMPARE(after, before);
        // El problema vuelve con ellos, sin tener que escanear.
        QTRY_VERIFY(!f.window->findChild<IssuesDialog *>());
        dialog = open();
        QVERIFY(dialog);
        QCOMPARE(dialog->model()->rowCount(), 3);
        dialog->reject();
        QVERIFY(f.errors.isEmpty());
    }

    // Contar lo elegido da lo mismo que preguntárselo a Qt, y con todo elegido no se nota.
    void selectedRowsAreCountedByRanges()
    {
        QStandardItemModel model(60000, 4);
        QItemSelectionModel selection(&model);
        const auto same = [&] {
            QList<int> rows;
            const QModelIndexList indexes = selection.selectedRows();
            for (const QModelIndex &index : indexes)
                rows << index.row();
            return selectedRowsOf(&selection) == rows;
        };
        const auto select = [&](int from, int to, QItemSelectionModel::SelectionFlags how) {
            selection.select(QItemSelection(model.index(from, 0), model.index(to, 0)), how);
        };
        QVERIFY(same());
        select(7, 7, QItemSelectionModel::ClearAndSelect); // una celda no es una fila
        QCOMPARE(selectedRowsOf(&selection), QList<int>());
        QVERIFY(same());
        const auto rows = QItemSelectionModel::Select | QItemSelectionModel::Rows;
        select(20, 40, rows);
        select(5, 9, rows);
        select(30, 50, rows); // encima de otro
        select(25, 26, QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
        select(40, 60, QItemSelectionModel::Toggle | QItemSelectionModel::Rows);
        QVERIFY(same());
        QVERIFY(!selectedRowsOf(&selection).isEmpty());
        select(0, 59999, rows);
        QVERIFY(same());
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 4; ++i)
            QCOMPARE(selectedRowsOf(&selection).size(), 60000);
        QVERIFY2(timer.elapsed() < allowed(50), qPrintable(QString::number(timer.elapsed())));
    }

    void sameFolderTwiceIsExplained()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.action(QStringLiteral("Añadir carpeta…"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(f.errors.size(), 1, 15000);
        QVERIFY(!f.errors.first().contains(f.dir.path()));
    }

    void preferencesAreRemembered()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window->setCoverView(false);
        f.window->orderBox()->setCurrentIndex(1);
        f.settings->setFontSize(15);
        f.window->close();
        f.start();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->model()->rowCount() == 3, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(f.window->table()->isVisible(), 15000);
        QCOMPARE(f.window->orderBox()->currentIndex(), 1);
        QCOMPARE(QApplication::font().pointSize(), 15);
        f.settings->setFontSize(0);
    }

    // «Revisar» tiene que verse sin bajar por el panel, también con la letra grande y la ventana
    // baja: si no, nadie lo encuentra.
    void maintenanceIsVisibleWithoutScrolling_data()
    {
        QTest::addColumn<int>("font");
        QTest::addColumn<int>("height");
        // La de 28 no cabe de alto en la ventana baja, pero tampoco debe cortarse de ancho.
        for (const int font : { 9, 12, 14, 16, 28 }) {
            for (const int height : { 640, 760 })
                QTest::addRow("letra %d, alto %d", font, height) << font << height;
        }
    }

    void maintenanceIsVisibleWithoutScrolling()
    {
        QFETCH(int, font);
        QFETCH(int, height);
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window->close();
        f.settings->setFontSize(font);
        f.start();
        f.window->resize(1180, height);
        QTRY_VERIFY_WITH_TIMEOUT(f.window->model()->rowCount() == 3, 15000);
        const QComboBox *box = f.window->filters()->maintenanceBox();
        const QScrollArea *area = nullptr;
        for (QWidget *p = box->parentWidget(); p && !area; p = p->parentWidget())
            area = qobject_cast<QScrollArea *>(p);
        QVERIFY(area);
        QRect place, view;
        const auto visible = [&] {
            place = QRect(box->mapTo(area->viewport(), QPoint(0, 0)), box->size());
            view = area->viewport()->rect();
            return view.left() <= place.left() && place.right() <= view.right()
                && (font > 16 || place.bottom() <= view.bottom());
        };
        // Los datos y la letra llegan por partes: se espera a que todo esté en su sitio, y se
        // comprueba que se queda ahí.
        bool good = QTest::qWaitFor(visible, 5000);
        QTest::qWait(150);
        good = good && visible();
        f.settings->setFontSize(0);
        QVERIFY2(good,
            qPrintable(QStringLiteral("de ancho acaba en %1 de %2; de alto, en %3 de %4; panel %5, mínimo %6, contenido %7")
                           .arg(place.right())
                           .arg(view.right())
                           .arg(place.bottom())
                           .arg(view.bottom())
                           .arg(area->width())
                           .arg(area->minimumWidth())
                           .arg(f.window->filters()->minimumSizeHint().width())));
    }

    // También está en el menú Ver, y los dos dicen lo mismo.
    void maintenanceIsInTheMenuToo()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Nadal, Eva - Mapa.pdf"), "%PDF-1.4");
        f.startWithBooks(4);
        const auto entry = [&](const QString &text) -> QAction * {
            const QList<QMenu *> menus = f.window->findChildren<QMenu *>();
            for (QMenu *menu : menus) {
                if (QString(menu->title()).remove(QLatin1Char('&')) != QStringLiteral("Revisar los libros"))
                    continue;
                emit menu->aboutToShow();
                const QList<QAction *> actions = menu->actions();
                for (QAction *a : actions) {
                    if (a->text() == text)
                        return a;
                }
            }
            return nullptr;
        };
        QAction *incomplete = entry(QStringLiteral("Con datos incompletos"));
        QVERIFY(incomplete && !incomplete->isChecked());
        incomplete->trigger();
        TRY_TITLES(QStringLiteral("Mapa"));
        QCOMPARE(f.window->filters()->filter().maintenance, Maintenance::Incomplete);
        QVERIFY(entry(QStringLiteral("Con datos incompletos"))->isChecked());
        f.window->filters()->clear();
        QVERIFY(entry(QStringLiteral("Todos los libros"))->isChecked());
    }

    // Al recuperar una copia se crea otra ventana: la letra del sistema no es la que dejó la anterior.
    void theSystemFontIsRemembered()
    {
        Fixture f;
        f.start();
        f.settings->setFontSize(0);
        f.start();
        const double system = QApplication::font().pointSizeF();
        f.settings->setFontSize(qRound(system) + 7);
        f.start();
        QCOMPARE(QApplication::font().pointSizeF(), qRound(system) + 7.0);
        f.settings->setFontSize(0);
        f.start();
        QCOMPARE(QApplication::font().pointSizeF(), system);
    }

    // El tamaño de la letra y el de las portadas van cada uno por su lado.
    void twoZooms()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const QFont font = QApplication::font();
        const auto *delegate = qobject_cast<CoverDelegate *>(f.window->coverList()->itemDelegate());
        QVERIFY(delegate);
        const QSize cover = delegate->coverSize();
        const QSize grid = f.window->coverList()->gridSize();

        f.window->coverSlider()->setValue(150);
        QCOMPARE(QApplication::font(), font);
        QCOMPARE(delegate->coverSize().height(), cover.height() * 3 / 2);
        QVERIFY(f.window->coverList()->gridSize().height() > grid.height());
        const QSize bigger = delegate->coverSize();

        f.action(QStringLiteral("Letra más grande"))->trigger();
        QCOMPARE(QApplication::font().pointSizeF(), qRound(font.pointSizeF()) + 1.0);
        QCOMPARE(delegate->coverSize(), bigger);
        f.action(QStringLiteral("Letra de tamaño normal"))->trigger();
        QCOMPARE(QApplication::font(), font);
        QCOMPARE(f.settings->fontSize(), 0); // la del sistema, aunque luego cambie

        f.action(QStringLiteral("Portadas más grandes"))->trigger();
        QCOMPARE(f.window->coverSlider()->value(), 160);
        f.action(QStringLiteral("Portadas más pequeñas"))->trigger();
        QCOMPARE(f.window->coverSlider()->value(), 150);

        // Se recuerda, sin pasar de los límites.
        f.window->close();
        f.start();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->model()->rowCount() == 3, 15000);
        delegate = qobject_cast<CoverDelegate *>(f.window->coverList()->itemDelegate());
        QCOMPARE(f.window->coverSlider()->value(), 150);
        QCOMPARE(delegate->coverSize(), bigger);
        f.settings->setCoverZoom(1000);
        QCOMPARE(f.settings->coverZoom(), int(Settings::maximumCoverZoom));
        f.settings->setCoverZoom(1);
        QCOMPARE(f.settings->coverZoom(), int(Settings::minimumCoverZoom));
        f.action(QStringLiteral("Portadas de tamaño normal"))->trigger();
        QCOMPARE(delegate->coverSize(), cover);

        // En la lista no hay portadas que agrandar.
        f.window->setCoverView(false);
        QVERIFY(!f.window->coverSlider()->isVisible());
        QVERIFY(!f.action(QStringLiteral("Portadas más grandes"))->isEnabled());
        f.window->setCoverView(true);
        QVERIFY(f.window->coverSlider()->isVisible());
        QVERIFY(f.action(QStringLiteral("Portadas más grandes"))->isEnabled());
    }

    void controlAndTheWheel()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        // Como si viniera del sistema: las demás, Qt no se las ofrece a los de detrás. QTest::wheelEvent
        // no está en Qt 6.4.
        const auto wheel = [](QWidget *over, int delta, Qt::KeyboardModifiers modifiers) {
            const QPointF at = over->rect().center();
            QWheelEvent event(
                at, over->mapToGlobal(at), QPoint(), QPoint(0, delta), Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
            QSpontaneKeyEvent::setSpontaneous(&event);
            qApp->notify(over, &event);
        };
        QWidget *covers = f.window->coverList()->viewport();
        const double font = QApplication::font().pointSizeF();

        // Sobre las portadas, las portadas.
        wheel(covers, 120, Qt::ControlModifier);
        QCOMPARE(f.window->coverSlider()->value(), 110);
        QCOMPARE(QApplication::font().pointSizeF(), font);
        wheel(covers, -240, Qt::ControlModifier);
        QCOMPARE(f.window->coverSlider()->value(), 90);
        // Un panel táctil manda trozos de paso; al cambiar de sentido se empieza de nuevo.
        for (int i = 0; i < 7; ++i)
            wheel(covers, 15, Qt::ControlModifier);
        QCOMPARE(f.window->coverSlider()->value(), 90);
        wheel(covers, 15, Qt::ControlModifier);
        QCOMPARE(f.window->coverSlider()->value(), 100);
        wheel(covers, 105, Qt::ControlModifier);
        wheel(covers, -15, Qt::ControlModifier);
        wheel(covers, 15, Qt::ControlModifier);
        wheel(covers, 15, Qt::ControlModifier);
        QCOMPARE(f.window->coverSlider()->value(), 100);
        // Sin Control, la rueda es para moverse.
        wheel(covers, 120, Qt::NoModifier);
        QCOMPARE(f.window->coverSlider()->value(), 100);

        // En lo demás, la letra, y una sola vez aunque el de debajo esté dentro de otros.
        for (QWidget *over : { static_cast<QWidget *>(f.window->searchBox()), static_cast<QWidget *>(f.window->panel()),
                 f.window->filters()->tree()->viewport(), static_cast<QWidget *>(f.window->orderBox()) }) {
            const double before = QApplication::font().pointSizeF();
            wheel(over, 120, Qt::ControlModifier);
            QCOMPARE(QApplication::font().pointSizeF(), qRound(before) + 1.0);
        }
        QCOMPARE(f.window->coverSlider()->value(), 100);
        QCOMPARE(f.window->orderBox()->currentIndex(), 0);
        f.window->setCoverView(false);
        const double before = QApplication::font().pointSizeF();
        wheel(f.window->table()->viewport(), -120, Qt::ControlModifier);
        QCOMPARE(QApplication::font().pointSizeF(), before - 1);

        // Un diálogo no es cosa suya.
        QDialog dialog(f.window.get());
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        wheel(&dialog, 120, Qt::ControlModifier);
        QCOMPARE(QApplication::font().pointSizeF(), before - 1);
        f.action(QStringLiteral("Letra de tamaño normal"))->trigger();
        QCOMPARE(QApplication::font().pointSizeF(), font);
    }

    // Al agrandar las portadas se sigue viendo lo que se estaba mirando.
    void zoomingKeepsThePlace()
    {
        Fixture f;
        for (int i = 0; i < 200; ++i)
            f.write(QStringLiteral("libros/Nadal, Eva - Viaje %1.txt").arg(i, 3, 10, QLatin1Char('0')), "hola");
        f.startWithBooks(200);
        QListView *list = f.window->coverList();
        const auto visible = [&](int row) {
            return list->viewport()->rect().contains(list->visualRect(f.window->model()->index(row, 0)));
        };
        f.select({ 120 });
        list->scrollTo(f.window->model()->index(120, 0));
        QTRY_VERIFY(visible(120));
        for (const int zoom : { 110, 160, 200, 120, 50, 100 }) {
            f.window->coverSlider()->setValue(zoom);
            QVERIFY2(visible(120), qPrintable(QString::number(zoom)));
        }
        f.action(QStringLiteral("Letra más grande"))->trigger();
        QVERIFY(visible(120));
        f.action(QStringLiteral("Letra de tamaño normal"))->trigger();
        QVERIFY(visible(120));
        // Si el elegido no se ve, manda lo que se ve.
        list->verticalScrollBar()->setValue(0);
        QTRY_VERIFY(visible(0));
        f.window->coverSlider()->setValue(200);
        QVERIFY(visible(0));
    }

    // Los recursos están en una biblioteca estática: si no se enlazan, no hay icono ni foto.
    void iconsAreBuiltIn()
    {
        for (const int size : { 16, 24, 32, 48, 64, 128, 256 }) {
            const QPixmap icon(QStringLiteral(":/icons/libros-%1.png").arg(size));
            QCOMPARE(icon.size(), QSize(size, size));
        }
        QVERIFY(!QPixmap(QStringLiteral(":/icons/manuel-arias-calleja.jpg")).isNull());
    }

    void about()
    {
        QCoreApplication::setApplicationVersion(QStringLiteral("9.8.7"));
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        // Con la letra grande crecen la foto y la ventana, y las frases no se parten.
        int width = 0;
        int photo = 0;
        for (const int font : { 9, 14 }) {
            f.settings->setFontSize(font);
            f.start();
            QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
            f.action(QStringLiteral("Acerca de Libros"))->trigger();
            auto *box = f.dialog<QMessageBox>();
            QVERIFY(box);
            QVERIFY(box->text().contains(QStringLiteral("9.8.7")));
            QVERIFY(box->text().contains(QStringLiteral("Manuel Arias Calleja")));
            const auto *label = box->findChild<QLabel *>(QStringLiteral("qt_msgbox_label"));
            QVERIFY(label);
            const QString line = QStringLiteral("Catálogo de libros electrónicos en Qt6 + C++20.");
            QVERIFY(box->text().contains(line));
            const int needed = label->fontMetrics().horizontalAdvance(line);
            // En una pantalla en la que no cabe, se parte: no hay otra.
            if (box->iconPixmap().width() + needed + 200 > box->screen()->availableSize().width()) {
                box->close();
                continue;
            }
            QTRY_VERIFY2(label->width() >= needed, qPrintable(QStringLiteral("%1 puntos: %2 de %3, ventana %4, foto %5, pantalla %6")
                    .arg(font).arg(label->width()).arg(needed).arg(box->width()).arg(box->iconPixmap().width()).arg(box->screen()->availableSize().width())));
            QVERIFY(box->width() > width);
            QVERIFY(box->iconPixmap().width() > photo);
            width = box->width();
            photo = box->iconPixmap().width();
            box->close();
        }
        f.settings->setFontSize(0);
    }

    void preferencesDialog()
    {
        PreferencesDialog untouched(QString(), 0);
        QCOMPARE(untouched.language(), QString());
        QCOMPARE(untouched.fontSize(), 0);
        PreferencesDialog chosen(QStringLiteral("en"), 14);
        QCOMPARE(chosen.language(), QStringLiteral("en"));
        QCOMPARE(chosen.fontSize(), 14);
    }

    // Con Calibre recién instalado, el primero de la lista del sistema para los epub es su editor.
    void theEditorIsNeverTheReader()
    {
        Desktop d;
        d.add(QStringLiteral("calibre-ebook-edit.desktop"), "E-book editor", "ebook-edit", epubType, "Office;WordProcessor");
        // Solo hay eso: mejor que nada.
        QCOMPARE(d.names(QStringLiteral("epub")), QStringList { QStringLiteral("Editor de Calibre") });
        d.add(QStringLiteral("calibre-gui.desktop"), "calibre", "calibre", epubType, "Office;");
        d.add(QStringLiteral("calibre-ebook-viewer.desktop"), "E-book viewer", "ebook-viewer", epubType, "Office;Viewer;");
        QCOMPARE(d.names(QStringLiteral("epub")), QStringList { QStringLiteral("Visor de Calibre") });
        // Ni aunque lo diga el sistema.
        d.write(QStringLiteral("usuario/mimeapps.list"),
            "[Default Applications]\napplication/epub+zip=calibre-ebook-edit.desktop\n");
        QCOMPARE(d.names(QStringLiteral("epub")), QStringList { QStringLiteral("Visor de Calibre") });
        // Uno hecho para leer novelas, delante.
        d.add(QStringLiteral("com.github.johnfactotum.Foliate.desktop"), "Foliate", "foliate", epubType, "Office;Viewer;");
        QCOMPARE(d.names(QStringLiteral("epub")),
            (QStringList { QStringLiteral("Foliate"), QStringLiteral("Visor de Calibre") }));
        // Pero lo que el usuario haya elegido en su escritorio, si sirve para leer, va antes.
        d.write(QStringLiteral("usuario/mimeapps.list"),
            "[Default Applications]\napplication/epub+zip=no-esta.desktop;calibre-ebook-viewer.desktop;\n");
        QCOMPARE(d.names(QStringLiteral("epub")),
            (QStringList { QStringLiteral("Visor de Calibre"), QStringLiteral("Foliate") }));
    }

    void whichProgramsAreOffered()
    {
        Desktop d;
        const QByteArray pdf = "application/pdf;";
        const QString format = QStringLiteral("pdf");
        d.add(QStringLiteral("gimp.desktop"), "Dibujo", "gimp", pdf, "Graphics;2DGraphics;RasterGraphics;");
        d.add(QStringLiteral("firefox.desktop"), "Navegador", "firefox", pdf + "text/html;", "Network;WebBrowser;");
        d.add(QStringLiteral("visor.desktop"), "Document Viewer", "evince", pdf, "Office;Viewer;VectorGraphics;", "%U",
            "Name[es]=Visor de documentos");
        d.add(QStringLiteral("otro.desktop"), "Visor de documentos", "atril", pdf, "Office;Viewer;");
        // Los de Okular no salen en el menú, y hay uno por formato.
        d.add(QStringLiteral("okular_pdf.desktop"), "Okular", "okular", pdf, "Graphics;Viewer;", "%U", "NoDisplay=true");
        d.add(QStringLiteral("okular_mas.desktop"), "Okular", "okular", pdf, "Graphics;Viewer;", "%U", "NoDisplay=true");
        d.add(QStringLiteral("vim.desktop"), "Vim", "vim", pdf + "text/plain;", "Utility;", "%F", "Terminal=true");
        d.add(QStringLiteral("quitado.desktop"), "Quitado", "quitado", pdf, "Viewer;");
        d.add(QStringLiteral("desinstalado.desktop"), "Desinstalado", "desinstalado", pdf, "Viewer;");
        QVERIFY(QFile::remove(d.program(QStringLiteral("desinstalado"))));
        d.add(QStringLiteral("tapado.desktop"), "Tapado", "tapado", pdf, "Viewer;");
        d.write(QStringLiteral("usuario/applications/tapado.desktop"), "[Desktop Entry]\nType=Application\nHidden=true\n");
        d.add(QStringLiteral("kde/anadido.desktop"), "Añadido", "anadido", "", "");
        d.write(QStringLiteral("usuario/mimeapps.list"),
            "[Added Associations]\napplication/pdf=kde-anadido.desktop;\n"
            "[Removed Associations]\napplication/pdf=quitado.desktop;\n");
        QCOMPARE(d.names(format),
            (QStringList { QStringLiteral("Okular"), QStringLiteral("Visor de documentos (evince)"),
                QStringLiteral("Visor de documentos (atril)"), QStringLiteral("Añadido"), QStringLiteral("Navegador") }));
        QCOMPARE(d.names(QStringLiteral("html")), QStringList { QStringLiteral("Navegador") });
        // Lo que no abre nadie, y lo que no es ningún formato.
        QCOMPARE(d.names(QStringLiteral("epub")), QStringList());
        QCOMPARE(d.names(QStringLiteral("xyz")), QStringList());
    }

    // El visor de Calibre abre formatos que su lanzador no dice; el sistema no sabría con qué abrirlos.
    void calibreOpensMoreThanItSays()
    {
        Desktop d;
        d.add(QStringLiteral("calibre-ebook-viewer.desktop"), "E-book viewer", "ebook-viewer", epubType, "Office;Viewer;");
        for (const char *format : { "azw3", "lit", "lrf", "chm", "pdb", "fb2", "cbr" })
            QCOMPARE(d.names(QLatin1String(format)), QStringList { QStringLiteral("Visor de Calibre") });
        QCOMPARE(d.names(QStringLiteral("pdf")), QStringList());
    }

    // Para los textos hay sobre todo editores: se ofrecen, pero detrás de los que son para leer.
    void plainTextAndDocuments()
    {
        Desktop d;
        const QByteArray types = "text/plain;application/msword;";
        d.add(QStringLiteral("kate.desktop"), "Kate", "kate", "text/plain;", "Utility;TextEditor;Development;");
        d.add(QStringLiteral("gedit.desktop"), "gedit", "gedit", types, "Utility;TextEditor;");
        d.write(QStringLiteral("usuario/mimeapps.list"), "[Default Applications]\ntext/plain=kate.desktop\n");
        QCOMPARE(d.names(QStringLiteral("txt")), (QStringList { QStringLiteral("Kate"), QStringLiteral("gedit") }));
        d.add(QStringLiteral("okular_txt.desktop"), "Okular", "okular", "text/plain;", "Graphics;Viewer;");
        d.add(QStringLiteral("writer.desktop"), "Writer", "libreoffice", types, "Office;WordProcessor;", "--writer %U");
        QCOMPARE(d.names(QStringLiteral("txt")),
            (QStringList { QStringLiteral("Okular"), QStringLiteral("Kate"), QStringLiteral("gedit") }));
        QCOMPARE(d.names(QStringLiteral("doc")), QStringList { QStringLiteral("Writer") });
    }

    void launchCommands_data()
    {
        QTest::addColumn<QByteArray>("arguments");
        QTest::addColumn<QStringList>("expected");
        const QString path = QStringLiteral("/libros/Año 1/50% \"uno\".epub");
        const QString url = QStringLiteral("file:///libros/A%C3%B1o%201/50%25%20%22uno%22.epub");
        QTest::newRow("ruta") << QByteArray("%f") << QStringList { path };
        QTest::newRow("rutas") << QByteArray("--nueva %F") << QStringList { QStringLiteral("--nueva"), path };
        QTest::newRow("url") << QByteArray("%u") << QStringList { url };
        QTest::newRow("urls") << QByteArray("%U") << QStringList { url };
        QTest::newRow("sin código") << QByteArray("-x") << QStringList { QStringLiteral("-x"), path };
        QTest::newRow("los demás") << QByteArray("%i %c --p=100%% %d %f")
                                   << QStringList { QStringLiteral("--icon"), QStringLiteral("libro"),
                                          QStringLiteral("El lector"), QStringLiteral("--p=100%"), path };
        QTest::newRow("comillas") << QByteArray(R"("con espacio" "a \\"b\\" \\$c" "" %f)")
                                  << QStringList { QStringLiteral("con espacio"), QStringLiteral("a \"b\" $c"), QString(),
                                         path };
    }

    void launchCommands()
    {
        QFETCH(QByteArray, arguments);
        QFETCH(QStringList, expected);
        Desktop d;
        d.add(QStringLiteral("lector.desktop"), "El lector", "lector", epubType, "Viewer;", arguments, "Icon=libro");
        const std::optional<Command> command = d.entries().command(
            QStringLiteral("lector.desktop"), QStringLiteral("/libros/Año 1/50% \"uno\".epub"));
        QVERIFY(command);
        QCOMPARE(command->program, d.program(QStringLiteral("lector")));
        QCOMPARE(command->arguments, expected);
    }

    // E-11: LibreOffice deja un fichero de bloqueo junto a lo que abre, salvo en modo de lectura.
    void libreOfficeOpensReadOnly()
    {
        Desktop d;
        const QString path = QStringLiteral("/libros/a.doc");
        const QString url = QStringLiteral("file:///libros/a.doc");
        d.add(QStringLiteral("writer.desktop"), "Writer", "libreoffice", "application/msword;", "WordProcessor;", "--writer %U");
        QCOMPARE(d.entries().command(QStringLiteral("writer.desktop"), path)->arguments,
            (QStringList { QStringLiteral("--writer"), QStringLiteral("--view"), url }));
        d.add(QStringLiteral("flatpak.desktop"), "Writer", "flatpak", "application/msword;", "WordProcessor;",
            "run --command=libreoffice --file-forwarding org.libreoffice.LibreOffice --writer @@u %U @@");
        const QStringList arguments = d.entries().command(QStringLiteral("flatpak.desktop"), path)->arguments;
        QCOMPARE(arguments.mid(4),
            (QStringList { QStringLiteral("--writer"), QStringLiteral("--view"), QStringLiteral("@@u"), url,
                QStringLiteral("@@") }));
        for (const char *program : { "libreoffice25.2", "libreoffice.writer", "lowriter" }) {
            d.add(QStringLiteral("otro.desktop"), "Writer", program, "application/msword;", "WordProcessor;", "%U");
            QCOMPARE(d.entries().command(QStringLiteral("otro.desktop"), path)->arguments,
                (QStringList { QStringLiteral("--view"), url }));
        }
    }

    // El lanzador puede sobrevivir a su programa también cuando empieza por «env», que siempre está.
    void uninstalledBehindEnv()
    {
        Desktop d;
        d.add(QStringLiteral("a.desktop"), "Lector", "lector", epubType, "Viewer;");
        const QByteArray program = d.program(QStringLiteral("lector")).toUtf8();
        const auto entry = [&](const QByteArray &exec) {
            d.write(QStringLiteral("sistema/applications/a.desktop"),
                "[Desktop Entry]\nType=Application\nName=Lector\nExec=env A=b \"" + exec + "\" %U\nMimeType=" + epubType + "\n");
        };
        entry(program);
#ifndef Q_OS_WIN
        QCOMPARE(d.entries().viewers(QStringLiteral("epub")).size(), 1);
#endif
        entry(program + "-no-esta");
        QCOMPARE(d.entries().viewers(QStringLiteral("epub")).size(), 0);
    }

    // El fichero puede ir dentro de otro argumento.
    void theFileInsideAnArgument()
    {
        Desktop d;
        d.add(QStringLiteral("a.desktop"), "Lector", "lector", epubType, "Viewer;", "--file=%f");
        d.add(QStringLiteral("b.desktop"), "Lector", "lector", epubType, "Viewer;", "--sin=100%%f");
        const QString path = QStringLiteral("/libros/a b.epub");
        QCOMPARE(d.entries().command(QStringLiteral("a.desktop"), path)->arguments,
            QStringList { QStringLiteral("--file=/libros/a b.epub") });
        QCOMPARE(d.entries().command(QStringLiteral("b.desktop"), path)->arguments,
            (QStringList { QStringLiteral("--sin=100%f"), path }));
    }

    void programsBehindALauncher()
    {
        Desktop d;
        d.add(QStringLiteral("a.desktop"), "Foliate", "flatpak", epubType, "Viewer;",
            "run --branch=stable --command=foliate --file-forwarding com.ejemplo.Foliate @@u %U @@");
        d.add(QStringLiteral("b.desktop"), "Otro", "flatpak", epubType, "Viewer;", "run --branch=stable org.ejemplo.Lector %U");
        d.add(QStringLiteral("d.desktop"), "Thorium", "thorium", {}, {}); // para que esté instalado
        d.add(QStringLiteral("c.desktop"), "Snap", "env", epubType, "Viewer;",
            "A=b C=d \"" + d.program(QStringLiteral("thorium")).toUtf8() + "\" %U");
        QMap<QString, QString> programs;
        for (const Viewer &viewer : d.entries().viewers(QStringLiteral("epub")))
            programs.insert(viewer.id, viewer.program);
        QCOMPARE(programs.value(QStringLiteral("a.desktop")), QStringLiteral("foliate"));
        QCOMPARE(programs.value(QStringLiteral("b.desktop")), QStringLiteral("lector"));
        QCOMPARE(programs.value(QStringLiteral("c.desktop")), QStringLiteral("thorium"));
        QCOMPARE(programName(QStringLiteral("C:\\Programas\\SumatraPDF.EXE")), QStringLiteral("sumatrapdf"));
    }

    void damagedLaunchers()
    {
        Desktop d;
        for (const QByteArray &data : { QByteArray(), QByteArray("[Desktop Entry"), QByteArray("=\n[]\nExec\n"),
                 QByteArray(5000, '\xff'), QByteArray("[Desktop Entry]\nType=Application\nMimeType=application/epub+zip;\n"),
                 QByteArray("[Desktop Entry]\nType=Application\nExec=\"sin cerrar %f\nMimeType=application/epub+zip;\n"),
                 QByteArray("[Desktop Entry]\nType=Application\nExec=\\\nMimeType=application/epub+zip;\n") }) {
            d.write(QStringLiteral("sistema/applications/roto.desktop"), data);
            d.write(QStringLiteral("usuario/mimeapps.list"), data);
            QCOMPARE(d.names(QStringLiteral("epub")), QStringList());
            QVERIFY(!d.entries().command(QStringLiteral("no-esta.desktop"), QStringLiteral("/a")));
        }
    }

    // Se elige en las preferencias, solo para los formatos que tienen más de un programa.
    void choosingTheProgram()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Sur/Notas - Eva Nadal.pdf"), "%PDF-1.4\n%%EOF\n");
        f.opener.installed = {
            { QStringLiteral("epub"),
                { { QStringLiteral("uno"), QStringLiteral("Lector uno"), {}, {} },
                    { QStringLiteral("dos"), QStringLiteral("Lector dos"), {}, {} } } },
            { QStringLiteral("pdf"), { { QStringLiteral("tres"), QStringLiteral("Lector tres"), {}, {} } } },
        };
        f.startWithBooks(4);
        const auto preferences = [&](const std::function<void(PreferencesDialog &)> &change, bool accept) {
            bool seen = false;
            QTimer::singleShot(0, f.window.get(), [&] {
                auto *dialog = f.dialog<PreferencesDialog>();
                if (!dialog)
                    return;
                seen = true;
                change(*dialog);
                accept ? dialog->accept() : dialog->reject();
            });
            f.action(QStringLiteral("Preferencias…"))->trigger();
            return seen;
        };
        const auto openWith = [&] {
            f.opener.with.clear();
            f.window->panel()->openButton()->click();
            (void)QTest::qWaitFor([&] { return !f.opener.with.isEmpty(); }, 15000);
            return f.opener.with.value(0, QStringLiteral("nada"));
        };
        f.window->coverList()->setCurrentIndex(f.window->model()->index(0, 0));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), albatros, 15000);
        QCOMPARE(openWith(), QString());
        QCOMPARE(f.opener.formats.last(), QStringLiteral("epub"));

        const QString epub = QStringLiteral("epub");
        QVERIFY(preferences(
            [&](PreferencesDialog &dialog) {
                QVERIFY(!dialog.viewerBox(QStringLiteral("pdf")));
                QComboBox *box = dialog.viewerBox(epub);
                QVERIFY(box);
                QCOMPARE(box->count(), 3);
                QCOMPARE(box->currentText(), QStringLiteral("El más adecuado (Lector uno)"));
                // Al bajar con la rueda no se cambia sin querer.
                QWheelEvent wheel(QPointF(5, 5), box->mapToGlobal(QPointF(5, 5)), QPoint(), QPoint(0, -120),
                    Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
                QApplication::sendEvent(box, &wheel);
                QCOMPARE(box->currentIndex(), 0);
                box->setCurrentIndex(2);
            },
            true));
        QCOMPARE(openWith(), QStringLiteral("dos"));
        // Cancelar no cambia nada, y lo elegido se recuerda.
        QVERIFY(preferences(
            [&](PreferencesDialog &dialog) {
                QCOMPARE(dialog.viewer(epub), QStringLiteral("dos"));
                dialog.viewerBox(epub)->setCurrentIndex(1);
            },
            false));
        QCOMPARE(openWith(), QStringLiteral("dos"));
        QCOMPARE(Settings(f.path(QStringLiteral("ajustes.ini"))).viewer(epub), QStringLiteral("dos"));
        // Si se desinstala, vuelve a valer el más adecuado.
        const QList<Viewer> left { f.opener.installed.value(epub).first() };
        QCOMPARE(chooseViewer(left, QStringLiteral("dos"))->id, QStringLiteral("uno"));
        QVERIFY(!chooseViewer({}, QStringLiteral("dos")));
        QVERIFY(preferences([&](PreferencesDialog &dialog) { dialog.viewerBox(epub)->setCurrentIndex(0); }, true));
        QCOMPARE(openWith(), QString());
    }

    // Con muchos formatos, las preferencias caben en la pantalla.
    void manyFormatsFitInThePreferences()
    {
        QList<FormatViewers> formats;
        for (int i = 0; i < 22; ++i)
            formats.append({ QStringLiteral("f%1").arg(i),
                { { QStringLiteral("a"), QStringLiteral("Visor de documentos"), {}, {} },
                    { QStringLiteral("b"), QStringLiteral("Okular"), {}, {} } },
                i == 3 ? QStringLiteral("b") : QStringLiteral("desinstalado") });
        PreferencesDialog dialog(QString(), 0, formats);
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));
        QVERIFY2(dialog.height() <= 600, qPrintable(QString::number(dialog.height())));
        QCOMPARE(dialog.viewer(QStringLiteral("f3")), QStringLiteral("b"));
        QCOMPARE(dialog.viewer(QStringLiteral("f4")), QString());
        // Y no se corta nada por la derecha.
        const auto *area = dialog.findChild<QScrollArea *>();
        QVERIFY(area);
        QTRY_VERIFY(area->viewport()->width() >= area->widget()->minimumSizeHint().width());
    }

    // La selección no debe tapar la portada.
    void theSelectedCoverIsVisible()
    {
        Fixture f;
        QImage image(200, 300, QImage::Format_RGB32);
        image.fill(Qt::red);
        QByteArray data;
        QBuffer buffer(&data);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        EpubOptions o;
        o.metadata = "<dc:title>Con portada</dc:title><dc:creator>Ana</dc:creator>"
                     "<meta name=\"cover\" content=\"c\"/>";
        o.manifest = "<item id=\"c\" href=\"img/portada.jpg\" media-type=\"image/png\"/>";
        o.cover = data;
        f.write(QStringLiteral("libros/a.epub"), makeEpub(o));
        f.startWithBooks(1);
        const QModelIndex index = f.window->model()->index(0, 0);
        QTRY_VERIFY_WITH_TIMEOUT(!index.data(BookModel::CoverRole).value<QPixmap>().isNull(), 15000);
        for (const bool selected : { false, true }) {
            QStyleOptionViewItem option;
            option.font = f.window->font();
            option.fontMetrics = QFontMetrics(option.font);
            option.rect = QRect(QPoint(0, 0), CoverDelegate().cellSize(option.fontMetrics));
            option.palette = f.window->palette();
            option.state = QStyle::State_Enabled | (selected ? QStyle::State_Selected | QStyle::State_HasFocus : QStyle::State_None);
            QImage canvas(option.rect.size(), QImage::Format_RGB32);
            canvas.fill(Qt::white);
            QPainter painter(&canvas);
            CoverDelegate().paint(&painter, option, index);
            painter.end();
            const QColor middle = canvas.pixelColor(option.rect.width() / 2, option.fontMetrics.height() * 5);
            QVERIFY2(middle.red() > 200 && middle.green() < 60 && middle.blue() < 60,
                qPrintable(QStringLiteral("%1 %2").arg(selected).arg(middle.name())));
        }
    }

    // Al refrescarse la ficha, siguen estando todos los ficheros y el que se hubiera elegido.
    void refreshingTheCardKeepsItsFiles()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.select({ 1, 2 });
        f.action(QStringLiteral("Agrupar: son el mismo libro"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->filesBox()->count(), 2, 15000);
        for (const int position : { 0, 1, 0 }) {
            f.window->panel()->filesBox()->setCurrentIndex(position);
            const qint64 chosen = f.window->panel()->selectedFile();
            f.library->loadBook(f.window->currentWork());
            QTest::qWait(80);
            QCOMPARE(f.window->panel()->filesBox()->count(), 2);
            QCOMPARE(f.window->panel()->selectedFile(), chosen);
        }
    }

    void editingABook()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const auto before = f.snapshot();
        f.chooseRow(1, faro);
        f.window->panel()->editButton()->click();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        QCOMPARE(dialog->titleEdit()->text(), faro);
        QCOMPARE(dialog->authorsEdit()->text(), QStringLiteral("Julio Ferrán"));
        dialog->titleEdit()->setText(QStringLiteral("Zarpar"));
        dialog->authorsEdit()->setText(QStringLiteral("Nadal, Eva; Ana Gil"));
        dialog->accept();
        TRY_TITLES(albatros, goleta, QStringLiteral("Zarpar"));
        // Sigue elegido, aunque haya cambiado de sitio.
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->titleText(), QStringLiteral("Zarpar"), 15000);
        QVERIFY(f.window->scanBar()->undoLabel()->text().contains(QStringLiteral("Zarpar")));
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("gil"));
        TRY_TITLES(QStringLiteral("Zarpar"));
        f.window->searchBox()->clear();
        emit f.window->scanBar()->undoLabel()->linkActivated(QStringLiteral("deshacer"));
        TRY_TITLES(albatros, faro, goleta);
        QTRY_VERIFY_WITH_TIMEOUT(f.undoText().isEmpty(), 15000);
        QCOMPARE(f.snapshot(), before); // corregir no toca los ficheros
        QCOMPARE(f.errors.size(), 0);
    }

    void invalidDataKeepsTheDialogOpen()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.chooseRow(1, faro);
        f.action(QStringLiteral("Corregir los datos…"))->trigger();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        dialog->isbnEdit()->setText(QStringLiteral("123"));
        dialog->accept();
        QVERIFY(dialog->isVisible() && dialog->problemLabel()->isVisible());
        dialog->isbnEdit()->setText(QStringLiteral("0-306-40615-2"));
        dialog->dateEdit()->setText(QStringLiteral("ayer"));
        dialog->accept();
        QVERIFY(dialog->isVisible());
        dialog->dateEdit()->setText(QStringLiteral("1985"));
        dialog->indexEdit()->setText(QStringLiteral("dos"));
        dialog->accept();
        QVERIFY(dialog->isVisible());
        dialog->indexEdit()->setText(QString());
        dialog->titleEdit()->setText(QStringLiteral(" "));
        dialog->accept();
        QVERIFY(dialog->isVisible());
        dialog->titleEdit()->setText(faro);
        dialog->accept();
        QVERIFY(!dialog->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!f.undoText().isEmpty(), 15000);
        QCOMPARE(f.errors.size(), 0);
    }

    void cancellingChangesNothing()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.chooseRow(1, faro);
        f.window->panel()->editButton()->click();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        dialog->titleEdit()->setText(QStringLiteral("Otro"));
        dialog->reject();
        QTest::qWait(150);
        QCOMPARE(f.titles(), (QStringList { albatros, faro, goleta }));
        // Y aceptar sin cambiar nada, tampoco.
        f.window->panel()->editButton()->click();
        auto *again = f.dialog<EditDialog>();
        QVERIFY(again && again->edit().isEmpty());
        again->accept();
        QTest::qWait(150);
        QVERIFY(f.undoText().isEmpty());
    }

    void editingSeveralBooks()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.select({ 0, 1 }); // Albatros y El faro, de distinto autor
        QTRY_VERIFY_WITH_TIMEOUT(f.window->panel()->selectionEditButton()->isVisible(), 15000);
        f.window->panel()->selectionEditButton()->click();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog && !dialog->isSingle());
        QVERIFY(!dialog->titleEdit()); // el título no se cambia en bloque
        QVERIFY(dialog->authorsEdit()->text().isEmpty()); // no coinciden
        QVERIFY(dialog->edit().isEmpty());
        dialog->publisherEdit()->setText(QStringLiteral("Editorial Inventada"));
        dialog->tagsEdit()->setText(QStringLiteral("Mar, Viajes"));
        dialog->accept();
        QTRY_VERIFY_WITH_TIMEOUT(f.undoText().contains(QStringLiteral("2")), 15000);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("viajes inventada"));
        TRY_TITLES(albatros, faro);
        f.undo();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->isEmptyResultShown(), 15000);
    }

    void groupingByHandAndSplitting()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.select({ 1, 2 });
        QTRY_VERIFY_WITH_TIMEOUT(f.window->panel()->selectionGroupButton()->isVisible(), 15000);
        f.window->panel()->selectionGroupButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 2, 15000);
        // El grupo se queda a la vista.
        QTRY_VERIFY_WITH_TIMEOUT(f.window->panel()->workId() != 0, 15000);
        f.clickLink(QStringLiteral("separar"));
        TRY_TITLES(albatros, faro, goleta);
        f.undo();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 2, 15000);
        f.undo();
        TRY_TITLES(albatros, faro, goleta);
    }

    void repeatedBooksAreOffered()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Sur/otra.epub"), QStringLiteral("Faro, El"), QStringLiteral("Ferrán, Julio"));
        f.book(QStringLiteral("Sur/mas.epub"), QStringLiteral("EL FARO"), QStringLiteral("Julio Ferrán"));
        f.startWithBooks(5);
        const auto before = f.snapshot();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->scanBar()->duplicatesLabel()->isVisible(), 15000);
        emit f.window->scanBar()->duplicatesLabel()->linkActivated(QStringLiteral("lista"));
        auto *dialog = f.dialog<DuplicatesDialog>();
        QVERIFY(dialog);
        QCOMPARE(dialog->model()->rowCount(), 1);
        const QModelIndex group = dialog->model()->index(0, 0);
        QCOMPARE(dialog->model()->rowCount(group), 3);
        QCOMPARE(dialog->model()->data(group, Qt::CheckStateRole).toInt(), int(Qt::Checked));
        // Los datos de cada uno llegan al mirarlos.
        const QModelIndex child = dialog->model()->index(1, 1, group);
        QTRY_COMPARE_WITH_TIMEOUT(child.data().toString(), QStringLiteral("Julio Ferrán"), 15000);
        dialog->groupButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!f.window->scanBar()->duplicatesLabel()->isVisible(), 15000);
        QCOMPARE(f.snapshot(), before);
        f.undo();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 5, 15000);
    }

    // Del menú a la papelera, y vuelta: se ve qué se quita, se pregunta, se dice y se deshace.
    void repeatedFilesGoToTheTrash()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Sur/otra.epub"), QStringLiteral("EL FARO"), QStringLiteral("Julio Ferrán"));
        QVERIFY(QFile::copy(
            f.path(QStringLiteral("libros/Sur/otra.epub")), f.path(QStringLiteral("libros/Sur/copia.epub"))));
        f.startWithBooks(5);
        const auto before = f.snapshot();
        f.action(QStringLiteral("Quitar ficheros repetidos…"))->trigger();
        auto *dialog = f.dialog<CleanupDialog>();
        QVERIFY(dialog);
        // De entrada, solo los idénticos.
        QCOMPARE(dialog->model()->discards().size(), 1);
        QVERIFY(dialog->externalBox()->isHidden() && dialog->formatsBox()->isHidden());
        dialog->identicalBox()->setChecked(false);
        QVERIFY(!dialog->removeButton()->isEnabled());
        dialog->identicalBox()->setChecked(true);
        // Un libro desmarcado no se toca, aunque cambien las reglas.
        const QModelIndex book = dialog->model()->index(0, 0);
        QCOMPARE(dialog->model()->rowCount(book), 3);
        dialog->model()->setData(book, Qt::Unchecked, Qt::CheckStateRole);
        dialog->sameFormatBox()->setChecked(true);
        QVERIFY(!dialog->removeButton()->isEnabled());
        dialog->model()->setData(dialog->model()->index(0, 0), Qt::Checked, Qt::CheckStateRole);
        dialog->sameFormatBox()->setChecked(false);

        f.answer = false;
        dialog->removeButton()->click();
        QCOMPARE(f.questions.size(), 1);
        QVERIFY(f.questions.first().contains(QStringLiteral("a la papelera")));
        QVERIFY(!f.questions.first().contains(QStringLiteral("del todo")));
        QCOMPARE(f.snapshot(), before);
        f.answer = true;
        dialog->removeButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog->isFinished(), 15000);
        QVERIFY2(dialog->text().contains(QStringLiteral("mandado 1 fichero")), qPrintable(dialog->text()));
        QVERIFY(dialog->keptList()->isHidden());
        QCOMPARE(f.trash->moved, 1);
        dialog->reject();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 4, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(f.undoText().contains(QStringLiteral("Quitado(s) 1 fichero(s)")), 15000);
        QCOMPARE(f.snapshot().size(), before.size() - 1);
        f.undo();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 5, 15000);
        // De la carpeta cambia la fecha; de los ficheros, nada.
        auto after = f.snapshot();
        after.insert(f.path(QStringLiteral("libros/Sur")), before.value(f.path(QStringLiteral("libros/Sur"))));
        QCOMPARE(after, before);
        // Rehacerlo lo vuelve a mandar, y al escanear no es ninguna novedad.
        emit f.window->scanBar()->undoLabel()->linkActivated(QStringLiteral("rehacer"));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 4, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(f.trash->moved, 2, 15000);
        f.library->scanAll();
        QTRY_VERIFY_WITH_TIMEOUT(!f.library->isScanning(), 15000);
        QCOMPARE(f.window->model()->rowCount(), 4);
        QVERIFY(!f.window->scanBar()->messageText().contains(QStringLiteral("ya no está")));
        QVERIFY(f.errors.isEmpty());
    }

    // De los repetidos marcados, y donde no hay papelera: se avisa antes, y luego no se ofrece deshacer.
    void withoutTrashTheyAreDeletedForGood()
    {
        Fixture f;
        f.trash->available = false;
        f.threeBooks();
        QVERIFY(
            QFile::copy(f.path(QStringLiteral("libros/Norte/uno.epub")), f.path(QStringLiteral("libros/copia.epub"))));
        f.startWithBooks(4);
        const auto files = f.snapshot();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->scanBar()->duplicatesLabel()->isVisible(), 15000);
        emit f.window->scanBar()->duplicatesLabel()->linkActivated(QStringLiteral("lista"));
        auto *duplicates = f.dialog<DuplicatesDialog>();
        QVERIFY(duplicates && duplicates->cleanupButton()->isEnabled());
        duplicates->cleanupButton()->click();
        auto *dialog = f.dialog<CleanupDialog>();
        QVERIFY(dialog);
        QVERIFY(dialog->model()->discards().value(0).permanent);
        dialog->removeButton()->click();
        QVERIFY(f.questions.value(0).contains(QStringLiteral("Vas a borrar del todo 1 fichero")));
        QTRY_VERIFY_WITH_TIMEOUT(dialog->isFinished(), 15000);
        QVERIFY(dialog->text().contains(QStringLiteral("borrado del todo 1 fichero")));
        dialog->reject();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
        QTRY_VERIFY(f.undoText().contains(QStringLiteral("Quitado")));
        QVERIFY(!f.undoText().contains(QStringLiteral("deshacer")));
        QCOMPARE(f.trash->moved, 0);
        QCOMPARE(f.snapshot().size(), files.size() - 1);
    }

    void withNothingRepeatedItSaysSo()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.action(QStringLiteral("Quitar ficheros repetidos…"))->trigger();
        auto *dialog = f.dialog<CleanupDialog>();
        QVERIFY(dialog);
        QVERIFY(dialog->removeButton()->isHidden());
        QVERIFY(dialog->text().contains(QStringLiteral("No hay ningún libro repetido")));
        dialog->reject();
    }

    // Los avisos de abajo se leen mejor que el resto, y con la letra grande no ensanchan la ventana: bajan de línea.
    void theStatusLineIsEasyToRead()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Sur/roto.epub"), "PK\x03\x04" + QByteArray(100, 'x'));
        f.book(QStringLiteral("Sur/otra.epub"), faro, QStringLiteral("Julio Ferrán"));
        f.startWithBooks(5);
        const ScanBar *bar = f.window->scanBar();
        QTRY_VERIFY_WITH_TIMEOUT(bar->duplicatesLabel()->isVisible(), 15000);
        QVERIFY(bar->duplicatesLabel()->font().pointSizeF() > QApplication::font().pointSizeF() * 1.1);
        const int minimum = bar->minimumSizeHint().width();
        // En una línea o en dos. No se compara con la altura de antes: puede contar aún el botón de parar, que es más alto.
        const int twoLines = bar->duplicatesLabel()->sizeHint().height() * 2;
        f.window->resize(700, 600);
        QTRY_VERIFY(bar->height() >= twoLines);
        QVERIFY(minimum < bar->duplicatesLabel()->sizeHint().width() * 2);
        // La barra crece antes de que lo de dentro se recoloque.
        QTRY_VERIFY(bar->rect().contains(QRect(bar->duplicatesLabel()->mapTo(bar, QPoint()), bar->duplicatesLabel()->size())));
        // Si caben, en una sola. Suelta, porque en Windows una ventana no puede ser más ancha que la pantalla.
        QWidget host;
        ScanBar loose(&host);
        loose.setBaseFont(QApplication::font());
        loose.setCount(QStringLiteral("5 libros"));
        loose.setDuplicates(1);
        loose.finish(1);
        host.show();
        loose.resize(3000, 50);
        QTRY_VERIFY(loose.minimumSizeHint().height() < twoLines);
        loose.resize(300, 50);
        QTRY_VERIFY(loose.minimumSizeHint().height() >= twoLines);
        loose.resize(3000, 50);
        QTRY_VERIFY(loose.minimumSizeHint().height() < twoLines);
    }

    void rejectedRepetitionsAreForgotten()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Sur/otra.epub"), faro, QStringLiteral("Julio Ferrán"));
        f.startWithBooks(4);
        QTRY_VERIFY_WITH_TIMEOUT(f.window->scanBar()->duplicatesLabel()->isVisible(), 15000);
        f.action(QStringLiteral("Libros repetidos…"))->trigger();
        auto *dialog = f.dialog<DuplicatesDialog>();
        QVERIFY(dialog);
        dialog->view()->setCurrentIndex(dialog->model()->index(0, 0));
        dialog->rejectButton()->click();
        QCOMPARE(dialog->model()->rowCount(), 0);
        QVERIFY(!dialog->groupButton()->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!f.window->scanBar()->duplicatesLabel()->isVisible(), 15000);
        dialog->reject();
        QCOMPARE(f.window->model()->rowCount(), 4);
    }

    void mergingAuthors()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Sur/mal.epub"), QStringLiteral("Mareas"), QStringLiteral("Jullio Ferrán"));
        f.startWithBooks(4);
        f.action(QStringLiteral("Autores…"))->trigger();
        auto *dialog = f.dialog<AuthorsDialog>();
        QVERIFY(dialog);
        QTRY_COMPARE_WITH_TIMEOUT(dialog->model()->rowCount(), 3, 15000);
        dialog->searchBox()->setText(QStringLiteral("nadal"));
        QCOMPARE(dialog->model()->rowCount(), 1);
        dialog->searchBox()->clear();
        dialog->similarBox()->setChecked(true);
        QCOMPARE(dialog->model()->rowCount(), 2);
        QVERIFY(!dialog->mergeButton()->isEnabled());
        dialog->view()->selectAll();
        QVERIFY(dialog->mergeButton()->isEnabled());
        dialog->askName = [](const QStringList &names, const QString &best) {
            return names.size() == 2 ? best : QString(); // el que tiene más libros
        };
        dialog->mergeButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->model()->rowCount(), 0, 15000); // ya no se parece ninguno
        dialog->similarBox()->setChecked(false);
        QTRY_COMPARE_WITH_TIMEOUT(dialog->model()->rowCount(), 2, 15000);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("julio ferran"));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
        f.undo();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 2, 15000);
        dialog->reject();
    }

    void renamingAnAuthorToOneThatExistsIsExplained()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.action(QStringLiteral("Autores…"))->trigger();
        auto *dialog = f.dialog<AuthorsDialog>();
        QVERIFY(dialog);
        QTRY_COMPARE_WITH_TIMEOUT(dialog->model()->rowCount(), 2, 15000);
        dialog->view()->selectRow(0);
        dialog->askName = [](const QStringList &names, const QString &) {
            return names.first() == QStringLiteral("Eva Nadal") ? QStringLiteral("Julio Ferrán")
                                                                : QStringLiteral("Eva Nadal");
        };
        dialog->renameButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(f.errors.size(), 1, 15000);
        QVERIFY(f.errors.first().contains(QStringLiteral("únelos")));
        dialog->askName = [](const QStringList &, const QString &) { return QStringLiteral("Zenobia Gil"); };
        dialog->view()->selectRow(0);
        dialog->renameButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!f.undoText().isEmpty(), 15000);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("zenobia"));
        QTRY_VERIFY_WITH_TIMEOUT(f.window->model()->rowCount() > 0, 15000);
        dialog->reject();
    }

    void incompleteBooksCanBeConfirmed()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Nadal, Eva - Mapa.pdf"), "%PDF-1.4");
        f.startWithBooks(4);
        QComboBox *box = f.window->filters()->maintenanceBox();
        box->setCurrentIndex(box->findData(int(Maintenance::Incomplete)));
        TRY_TITLES(QStringLiteral("Mapa"));
        f.chooseRow(0, QStringLiteral("Mapa"));
        f.clickLink(QStringLiteral("confirmar"));
        QTRY_VERIFY_WITH_TIMEOUT(f.window->isEmptyResultShown(), 15000);
        f.undo();
        TRY_TITLES(QStringLiteral("Mapa"));
    }

    void savedSearches()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QTreeWidget *tree = f.window->filters()->tree();
        tree->setCurrentItem(tree->topLevelItem(1)->child(0)); // Norte
        TRY_TITLES(faro, goleta);
        QTest::keyClicks(f.window->searchBox(), QStringLiteral("goleta"));
        TRY_TITLES(goleta);
        f.window->askText = [](const QString &, const QString &value) { return QStringLiteral("Mi ") + value; };
        f.action(QStringLiteral("Guardar esta búsqueda…"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 3, 15000);
        QCOMPARE(tree->topLevelItem(2)->child(0)->text(0), QStringLiteral("Mi goleta"));
        QTRY_VERIFY_WITH_TIMEOUT(f.window->model()->rowCount() == 1, 15000);
        f.window->searchBox()->clear();
        f.window->filters()->clear();
        TRY_TITLES(albatros, faro, goleta);
        tree->setCurrentItem(tree->topLevelItem(2)->child(0));
        TRY_TITLES(goleta);
        QCOMPARE(f.window->searchBox()->text(), QStringLiteral("goleta"));
        QCOMPARE(f.window->filters()->filter().folder, QStringLiteral("Norte"));
        // Siguen ahí en el siguiente arranque.
        f.start();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->filters()->tree()->topLevelItemCount(), 3, 15000);
        f.library->deleteSearch(f.window->filters()->savedSearches().first().id);
        QTRY_COMPARE_WITH_TIMEOUT(f.window->filters()->tree()->topLevelItemCount(), 2, 15000);
    }

    // Lo que se puede deshacer se recuerda de una vez para otra.
    void undoSurvivesRestart()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.select({ 1, 2 });
        f.action(QStringLiteral("Agrupar: son el mismo libro"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 2, 15000);
        f.start();
        QTRY_VERIFY_WITH_TIMEOUT(!f.undoText().isEmpty(), 15000);
        f.undo();
        TRY_TITLES(albatros, faro, goleta);
    }

    void editingWhileScanning()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        for (int i = 0; i < 400; ++i)
            f.book(QStringLiteral("Mas/%1.epub").arg(i), QStringLiteral("Zeta %1").arg(i), QStringLiteral("Ana Gil"));
        f.action(QStringLiteral("Actualizar"))->trigger();
        f.select({ 0 });
        f.window->panel();
        f.action(QStringLiteral("Corregir los datos…"))->trigger();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        dialog->publisherEdit()->setText(QStringLiteral("Inventada"));
        dialog->accept();
        QTRY_VERIFY_WITH_TIMEOUT(!f.undoText().isEmpty(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!f.library->isScanning(), 20000);
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 403, 20000);
        QCOMPARE(f.errors.size(), 0);
    }

    void copyingToTheReader()
    {
        Fixture f;
        f.threeBooks();
        const auto before = f.snapshot();
        f.connectReader({ QStringLiteral(".kobo") }, QStringLiteral("KOBOeReader"));
        f.startWithBooks(3);
        TRY_TITLES(albatros, faro, goleta);
        f.select({ 0, 2 });
        QTest::mouseClick(f.window->panel()->selectionCopyButton(), Qt::LeftButton);
        auto *dialog = f.dialog<CopyDialog>();
        QVERIFY(dialog);
        QCOMPARE(dialog->devicesBox()->count(), 1);
        QVERIFY(dialog->devicesBox()->currentText().startsWith(QStringLiteral("Kobo")));
        // Hasta que no se dice que sí, nada.
        QVERIFY(!QFileInfo::exists(f.path(QStringLiteral("KOBOeReader/Libros"))));
        QTest::mouseClick(dialog->copyButton(), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->isFinished(), 15000);
        QCOMPARE(QDir(f.path(QStringLiteral("KOBOeReader/Libros"))).entryList(QDir::Files),
            (QStringList { QStringLiteral("Albatros - Eva Nadal.epub"), QStringLiteral("La goleta - Julio Ferrán.epub") }));
        QVERIFY(dialog->resultText().contains(QStringLiteral("2")));
        QVERIFY(dialog->resultText().contains(QStringLiteral("Kobo")));
        QVERIFY(!dialog->skippedList()->isVisible());
        dialog->closeButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->findChildren<CopyDialog *>().isEmpty(), 15000);
        // La selección sigue, los libros no se han tocado y no hay nada que deshacer.
        QCOMPARE(f.window->selectedWorks().size(), 2);
        QCOMPARE(f.snapshot(), before);
        QVERIFY(f.undoText().isEmpty());
        QCOMPARE(f.errors.size(), 0);
    }

    void withoutAReaderItIsExplained()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QAction *copy = f.action(QStringLiteral("Copiar al eReader…"));
        QVERIFY(copy);
        f.window->coverList()->selectionModel()->clear();
        QTRY_VERIFY_WITH_TIMEOUT(!copy->isEnabled(), 15000); // sin ningún libro elegido
        f.chooseRow(1, faro);
        QVERIFY(copy->isEnabled());
        copy->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(f.errors.size(), 1, 15000);
        QVERIFY(f.errors.first().contains(QStringLiteral("eReader")));
        QVERIFY(f.window->findChildren<CopyDialog *>().isEmpty());
    }

    void booksTheReaderCannotOpenAreListed()
    {
        Fixture f;
        f.threeBooks();
        f.connectReader({ QStringLiteral("documents"), QStringLiteral("system/thumbnails") }, QStringLiteral("Kindle"));
        f.connectReader({}, QStringLiteral("MEMORIA"));
        f.startWithBooks(3);
        f.chooseRow(1, faro);
        QTest::mouseClick(f.window->panel()->copyButton(), Qt::LeftButton);
        auto *dialog = f.dialog<CopyDialog>();
        QVERIFY(dialog);
        QCOMPARE(dialog->devicesBox()->count(), 2);
        QCOMPARE(dialog->devicesBox()->currentIndex(), 0); // el reconocido
        dialog->copyButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog->isFinished(), 15000);
        QVERIFY(dialog->skippedList()->isVisible());
        QCOMPARE(dialog->skippedList()->count(), 1);
        QVERIFY(dialog->skippedList()->item(0)->text().contains(faro));
        QVERIFY(dialog->skippedList()->item(0)->text().contains(QStringLiteral("EPUB")));
        QVERIFY(QDir(f.path(QStringLiteral("Kindle/documents"))).isEmpty());
    }

    void convertingToEpub()
    {
        Fixture f;
        f.converter = Converter { QStringLiteral(FAKE_CONVERT), {} };
        f.threeBooks();
        f.write(QStringLiteral("libros/Nadal, Eva - Bruma.txt"), "uno");
        f.write(QStringLiteral("libros/Nadal, Eva - Cala.txt"), "FALLA");
        const auto before = f.snapshot();
        f.startWithBooks(5);
        TRY_TITLES(albatros, QStringLiteral("Bruma"), QStringLiteral("Cala"), faro, goleta);
        QAction *convert = f.action(QStringLiteral("Convertir a EPUB…"));
        QVERIFY(convert);
        f.window->coverList()->selectionModel()->clear();
        QTRY_VERIFY_WITH_TIMEOUT(!convert->isEnabled(), 15000); // sin ningún libro elegido
        f.select({ 0, 1, 2 });
        QTRY_VERIFY_WITH_TIMEOUT(convert->isEnabled(), 15000);
        convert->trigger();
        auto *dialog = f.dialog<ConvertDialog>();
        QVERIFY(dialog);
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Choosing, 15000);
        const QString folder = f.path(QStringLiteral("Libros convertidos"));
        QCOMPARE(dialog->folder(), folder);
        QVERIFY(!dialog->checkButton()->isVisible());
        // Hasta que no se dice que sí, nada.
        QVERIFY(!QFileInfo::exists(folder));
        QTest::mouseClick(dialog->convertButton(), Qt::LeftButton);
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Finished, 15000);
        const QString made = QStringLiteral("Bruma - Eva Nadal.epub");
        QCOMPARE(QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
            QStringList { made });
        QVERIFY(dialog->text().contains(QStringLiteral("colección «Libros convertidos»")));
        QVERIFY(dialog->text().contains(QStringLiteral("EPUB"))); // el que ya lo estaba
        QCOMPARE(dialog->skippedList()->count(), 1);
        QVERIFY(dialog->skippedList()->isVisible());
        QVERIFY(dialog->skippedList()->item(0)->text().startsWith(QStringLiteral("Cala")));
        dialog->showButton()->click();
        QCOMPARE(f.opener.shown.size(), 1);
        QCOMPARE(QFileInfo(f.opener.shown.first()).fileName(), made);
        QVERIFY(dialog->joinButton()->isVisible()); // se ofrece, y no se hace si no se pide
        QCOMPARE(dialog->focusWidget(), dialog->closeButton());
        dialog->closeButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->findChildren<ConvertDialog *>().isEmpty(), 15000);
        // El convertido sale en la lista, en su propia colección, sin tener que hacer nada.
        TRY_TITLES(albatros, QStringLiteral("Bruma"), QStringLiteral("Bruma"), QStringLiteral("Cala"), faro, goleta);
        QTRY_COMPARE_WITH_TIMEOUT(f.window->filters()->tree()->topLevelItemCount(), 3, 15000); // todas, y las dos
        // La selección sigue, los libros no se han tocado y no hay nada que deshacer.
        QCOMPARE(f.window->selectedWorks().size(), 3);
        QCOMPARE(f.snapshot(), before);
        QVERIFY(f.undoText().isEmpty());
        QCOMPARE(f.errors.size(), 0);
    }

    // Cada convertido con su original, en un solo libro, si se quiere; y se deshace.
    void convertedBooksJoinTheirOriginals()
    {
        Fixture f;
        f.converter = Converter { QStringLiteral(FAKE_CONVERT), {} };
        f.write(QStringLiteral("libros/Nadal, Eva - Bruma.txt"), "uno");
        f.write(QStringLiteral("libros/Nadal, Eva - Cala.txt"), "dos");
        f.write(QStringLiteral("libros/Ferrán, Julio - El faro.txt"), "tres");
        const auto before = f.snapshot();
        f.startWithBooks(3);
        const QString bruma = QStringLiteral("Bruma"), cala = QStringLiteral("Cala");
        TRY_TITLES(bruma, cala, faro);
        const auto convert = [&](const QList<int> &rows) {
            f.window->coverList()->selectionModel()->clear();
            f.select(rows);
            QAction *action = f.action(QStringLiteral("Convertir a EPUB…"));
            (void)QTest::qWaitFor([&] { return action->isEnabled(); }, 15000);
            action->trigger();
            auto *dialog = f.dialog<ConvertDialog>();
            (void)QTest::qWaitFor([&] { return dialog && dialog->stage() == ConvertDialog::Stage::Choosing; }, 15000);
            return dialog;
        };
        auto *dialog = convert({ 0, 1 });
        QVERIFY(dialog);
        QVERIFY(!dialog->joinButton()->isVisible());
        dialog->convertButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Finished, 15000);
        QVERIFY(dialog->joinButton()->isVisible());
        const QString offer = dialog->note();
        QVERIFY(!offer.isEmpty());
        // Enseguida, sin esperar a que el escaneo los meta en el catálogo.
        dialog->joinButton()->click();
        QVERIFY(!dialog->joinButton()->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->joinButton()->isVisible(), 15000);
        QVERIFY(dialog->note() != offer);
        QCOMPARE(dialog->focusWidget(), dialog->closeButton());
        QVERIFY2(dialog->note().startsWith(QStringLiteral("2 ")), qPrintable(dialog->note()));
        dialog->closeButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->findChildren<ConvertDialog *>().isEmpty(), 15000);
        TRY_TITLES(bruma, cala, faro);
        QTRY_VERIFY_WITH_TIMEOUT(!f.window->scanBar()->duplicatesLabel()->isVisible(), 15000); // no hay repetidos
        QTRY_VERIFY_WITH_TIMEOUT(!f.undoText().isEmpty(), 15000);
        f.library->undo();
        TRY_TITLES(bruma, bruma, cala, cala, faro);

        // Los que ya estaban convertidos también se pueden juntar, otro día.
        const QList<qint64> works = f.window->model()->works();
        const int original = works[0] < works[1] ? 0 : 1; // el que se catalogó antes
        dialog = convert({ original });
        QVERIFY(dialog);
        dialog->convertButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Finished, 15000);
        QVERIFY(dialog->joinButton()->isVisible());
        dialog->joinButton()->click();
        dialog->closeButton()->click(); // sin esperar: se hace igual
        TRY_TITLES(bruma, cala, cala, faro);
        QCOMPARE(f.snapshot(), before);
        QCOMPARE(f.errors.size(), 0);
    }

    // Se explica cómo instalarlo y, al hacerlo, se sigue sin salir de ahí.
    void withoutCalibreItIsExplained()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.chooseRow(1, faro);
        f.action(QStringLiteral("Convertir a EPUB…"))->trigger();
        auto *dialog = f.dialog<ConvertDialog>();
        QVERIFY(dialog);
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Missing, 15000);
        const InstallHelp help = calibreHelp(installPlatform());
        for (const QString &step : help.steps)
            QVERIFY2(dialog->text().contains(step), qPrintable(step));
        QCOMPARE(dialog->pageButton()->isVisible(), !help.page.isEmpty());
        QCOMPARE(dialog->commandBox()->isVisible(), !help.command.isEmpty());
        QCOMPARE(dialog->commandBox()->text(), help.command);
        QVERIFY(!dialog->convertButton()->isVisible());
        QStringList pages;
        dialog->openPage = [&](const QString &url) { pages << url; };
        if (!help.page.isEmpty()) {
            dialog->pageButton()->click();
            QCOMPARE(pages, QStringList { help.page });
        }
        if (!help.command.isEmpty()) {
            dialog->copyCommandButton()->click();
            QCOMPARE(QGuiApplication::clipboard()->text(), help.command);
        }
        // Todavía no.
        QVERIFY(dialog->note().isEmpty());
        dialog->checkButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog->stage() == ConvertDialog::Stage::Missing && !dialog->note().isEmpty(), 15000);
        // Y ahora sí.
        f.converter = Converter { QStringLiteral(FAKE_CONVERT), {} };
        dialog->checkButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Choosing, 15000);
        QVERIFY(!dialog->commandBox()->isVisible());
        QVERIFY(!dialog->pageButton()->isVisible());
        QCOMPARE(f.errors.size(), 0);
    }

    // Entre los libros no se guarda: se dice al elegir la carpeta, y sigue la que había. En otra, sí, en una propia
    // que se hace dentro y que se recuerda.
    void convertedBooksGoOutsideTheCollections()
    {
        Fixture f;
        f.converter = Converter { QStringLiteral(FAKE_CONVERT), {} };
        f.write(QStringLiteral("libros/Ferrán, Julio - El faro.txt"), "uno");
        f.write(QStringLiteral("libros/Nadal, Eva - Bruma.txt"), "dos");
        f.write(QStringLiteral("otra/Nadal, Eva - No es de aquí.txt"), "esto no se cataloga");
        const auto before = f.snapshot();
        f.startWithBooks(2);
        const auto open = [&](int row, const QString &title) {
            f.chooseRow(row, title);
            f.action(QStringLiteral("Convertir a EPUB…"))->trigger();
            auto *dialog = f.dialog<ConvertDialog>();
            (void)QTest::qWaitFor([&] { return dialog && dialog->stage() == ConvertDialog::Stage::Choosing; }, 15000);
            return dialog;
        };
        TRY_TITLES(QStringLiteral("Bruma"), faro);
        auto *dialog = open(1, faro);
        QVERIFY(dialog);
        QCOMPARE(dialog->stage(), ConvertDialog::Stage::Choosing);
        const QString first = dialog->folder();
        QString answer = f.folder;
        dialog->askFolder = [&](const QString &) { return answer; };
        dialog->folderButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog->note().contains(QStringLiteral("«libros»")), 15000);
        QCOMPARE(dialog->folder(), first);
        answer.clear(); // se arrepiente de elegir
        dialog->folderButton()->click();
        QCOMPARE(dialog->folder(), first);
        answer = f.path(QStringLiteral("otra"));
        const QString own = answer + QStringLiteral("/Libros convertidos");
        dialog->folderButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->folder(), own, 15000);
        QVERIFY(!dialog->note().contains(QStringLiteral("«libros»")));
        QVERIFY(dialog->convertButton()->isEnabled());
        dialog->convertButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Finished, 15000);
        QCOMPARE(QDir(own).entryList(QDir::Files), QStringList { QStringLiteral("El faro - Julio Ferrán.epub") });
        QVERIFY(!QFileInfo::exists(first));
        QCOMPARE(f.settings->conversionFolder(), own);
        dialog->closeButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->findChildren<ConvertDialog *>().isEmpty(), 15000);
        // Lo demás que había en la carpeta elegida no se cataloga.
        TRY_TITLES(QStringLiteral("Bruma"), faro, faro);

        // La siguiente vez, en la misma, aunque ya sea una colección.
        dialog = open(0, QStringLiteral("Bruma"));
        QVERIFY(dialog);
        QCOMPARE(dialog->folder(), own);
        dialog->convertButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Finished, 15000);
        QCOMPARE(QDir(own).entryList(QDir::Files).size(), 2);
        TRY_TITLES(QStringLiteral("Bruma"), QStringLiteral("Bruma"), faro, faro);
        QCOMPARE(f.snapshot(), before);
        QCOMPARE(f.errors.size(), 0);
    }

    void aConversionCanBeStopped()
    {
        Fixture f;
        f.converter = Converter { QStringLiteral(FAKE_CONVERT), {} };
        f.write(QStringLiteral("libros/Ferrán, Julio - El faro.txt"), "LENTO");
        f.startWithBooks(1);
        f.chooseRow(0, faro);
        f.action(QStringLiteral("Convertir a EPUB…"))->trigger();
        auto *dialog = f.dialog<ConvertDialog>();
        QVERIFY(dialog);
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Choosing, 15000);
        dialog->convertButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog->text().contains(faro), 15000);
        dialog->closeButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(dialog->stage(), ConvertDialog::Stage::Finished, 15000);
        QVERIFY(dialog->isVisible()); // se queda para decirlo
        QVERIFY(dialog->text().contains(QStringLiteral("parado")));
        QVERIFY(!dialog->showButton()->isVisible());
        QVERIFY(!QFileInfo::exists(f.path(QStringLiteral("Libros convertidos"))));
        QCOMPARE(f.window->filters()->tree()->topLevelItemCount(), 2); // sin ninguno, no hay colección
    }

    void calibreIsExplainedForEachSystem()
    {
        const auto platform = [](const char *text) { return linuxPlatform(QString::fromLatin1(text)); };
        QCOMPARE(platform("PRETTY_NAME=\"Debian GNU/Linux 13\"\nID=debian\n"), InstallPlatform::Debian);
        QCOMPARE(platform("ID=linuxmint\nID_LIKE=\"ubuntu debian\"\n"), InstallPlatform::Debian);
        QCOMPARE(platform("ID=fedora\n"), InstallPlatform::Fedora);
        QCOMPARE(platform("ID='opensuse-leap'\nID_LIKE='suse opensuse'\n"), InstallPlatform::Suse);
        QCOMPARE(platform("ID=manjaro\nID_LIKE=arch\n"), InstallPlatform::Arch);
        QCOMPARE(platform("ID=\"rocky\"\nID_LIKE=\"rhel centos fedora\"\n"), InstallPlatform::OtherLinux);
        QCOMPARE(platform("ID=nixos\n"), InstallPlatform::OtherLinux);
        QCOMPARE(platform(""), InstallPlatform::OtherLinux);

        for (const InstallPlatform each : { InstallPlatform::Windows, InstallPlatform::Debian, InstallPlatform::Fedora,
                 InstallPlatform::Suse, InstallPlatform::Arch, InstallPlatform::OtherLinux }) {
            const InstallHelp help = calibreHelp(each);
            QVERIFY(help.steps.size() >= 3);
            // De una forma o de otra: con una orden o desde su página.
            QVERIFY(help.command.isEmpty() != help.page.isEmpty());
            QVERIFY(help.command.isEmpty() || help.command.endsWith(QStringLiteral(" calibre")));
            QVERIFY(help.page.isEmpty() || help.page.startsWith(QStringLiteral("https://calibre-ebook.com/")));
            // Lo último es volver y pulsar el botón, que se llama así.
            QVERIFY(help.steps.last().contains(QStringLiteral("«Ya está instalado»")));
        }
        QVERIFY(calibreHelp(InstallPlatform::Windows).page.endsWith(QStringLiteral("windows")));
    }

    // Con miles de libros solo se piden los datos de los que se ven.
    void onlyVisibleRowsAreLoaded()
    {
        Fixture f;
        for (int i = 0; i < 600; ++i)
            f.write(QStringLiteral("libros/Ferrán, Julio - Libro %1.pdf").arg(i, 4, 10, QLatin1Char('0')), "%PDF-1.4");
        f.startWithBooks(600);
        QTest::qWait(300);
        // Sin mirar el último, sus datos no están; al mirarlo, llegan.
        const QModelIndex last = f.window->model()->index(599, BookModel::TitleColumn);
        QVERIFY(last.data().toString().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(last.data().toString(), QStringLiteral("Libro 0599"), 15000);
    }

    // Al acabar de escanear se hace una copia, sin que nadie la pida; y solo una al día.
    void backupsAreAutomatic()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const Backups backups(f.path(QStringLiteral("datos/c.sqlite")));
        QTRY_COMPARE_WITH_TIMEOUT(backups.list().size(), 1, 15000);
        // `scanIdle` sale del hilo de la ventana: aquí sí vale un QSignalSpy.
        QSignalSpy idle(f.library.get(), &Library::scanIdle);
        f.library->scanAll();
        QTRY_COMPARE_WITH_TIMEOUT(idle.size(), 1, 15000);
        QTest::qWait(300);
        QCOMPARE(backups.list().size(), 1);
        QVERIFY(f.errors.isEmpty());
    }

    void aBackupCanBeRecovered()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const Backups backups(f.path(QStringLiteral("datos/c.sqlite")));
        QTRY_COMPARE_WITH_TIMEOUT(backups.list().size(), 1, 15000);
        QString wanted;
        f.window->requestRestore = [&](const QString &path) { wanted = path; };
        f.library->loadBackups();
        QTRY_VERIFY(f.window->findChild<BackupsDialog *>());
        auto *dialog = f.window->findChild<BackupsDialog *>();
        QCOMPARE(dialog->table()->rowCount(), 1);
        QVERIFY(!dialog->restoreButton()->isEnabled());
        dialog->table()->selectRow(0);
        QVERIFY(dialog->restoreButton()->isEnabled());
        // Antes pregunta.
        f.answer = false;
        dialog->restoreButton()->click();
        QCOMPARE(f.questions.size(), 1);
        QVERIFY(wanted.isEmpty());
        f.answer = true;
        dialog->restoreButton()->click();
        QCOMPARE(wanted, backups.list().first().path);

        // Lo que hace el programa a continuación: cerrarlo todo, cambiarlo y volver a empezar.
        dialog->close();
        f.window.reset();
        f.library.reset();
        Backups(f.path(QStringLiteral("datos/c.sqlite"))).restore(wanted);
        f.start();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
    }

    // Al cerrar, el catálogo queda en un solo fichero: lo último no se queda en el diario.
    void closingLeavesASingleFile()
    {
        Fixture f;
        int left = 0;
        for (int i = 0; i < 40; ++i) {
            f.library = std::make_unique<Library>(f.path(QStringLiteral("datos/c.sqlite")), f.readers);
            QSignalSpy ready(f.library.get(), &Library::searchDone);
            f.library->open();
            f.library->saveSearch(QStringLiteral("b%1").arg(i), QStringLiteral("x"));
            f.library->scanAll();
            f.library->loadFacets();
            f.library->search({});
            QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 15000);
            QTest::qWait(10);
            f.library.reset();
            left += QFile::exists(f.path(QStringLiteral("datos/c.sqlite-wal"))) ? 1 : 0;
        }
        QCOMPARE(left, 0);
    }

    // El ciclo entero, como lo hace el programa: se estropea el catálogo, se ofrece la copia, se
    // recupera y la ventana vuelve a abrirse con los libros.
    void theWholeRecovery()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const QString catalog = f.path(QStringLiteral("datos/c.sqlite"));
        QTRY_COMPARE_WITH_TIMEOUT(Backups(catalog).list().size(), 1, 15000);
        f.damageCatalog();

        int windows = 0, rows = 0;
        QTimer watchdog;
        watchdog.setSingleShot(true);
        connect(&watchdog, &QTimer::timeout, qApp, [] { QCoreApplication::exit(99); });
        watchdog.start(20000);
        const int code = runSession({ catalog, f.path(QStringLiteral("cache")), f.readers, *f.settings, f.opener,
            [&](MainWindow &window) {
                ++windows;
                window.askConfirmation = [&](const QString &text, const QString &) {
                    f.questions << text;
                    return true;
                };
                window.showError = [&](const QString &text) { f.errors << text; };
                auto *poll = new QTimer(&window);
                connect(poll, &QTimer::timeout, &window, [&rows, &window, model = window.model()] {
                    rows = model->rowCount();
                    if (rows == 3)
                        window.close();
                });
                poll->start(20);
            } });
        QCOMPARE(code, 0);
        QCOMPARE(windows, 2);
        QCOMPARE(rows, 3);
        QCOMPARE(f.questions.size(), 1);
        QCOMPARE(f.errors, QStringList { QStringLiteral("Se ha recuperado la copia de seguridad.") });
        const QStringList kept = QFileInfo(catalog).dir().entryList({ QStringLiteral("*.antes-de-recuperar-*") });
        QCOMPARE(kept.size(), 1);
        QFile aside(QFileInfo(catalog).dir().filePath(kept.first()));
        QVERIFY(aside.open(QIODevice::ReadOnly));
        QCOMPARE(aside.readAll(), QByteArray(20000, 'z'));
    }

    // Si no se puede abrir por otra cosa, no se ofrece cambiar uno bueno por uno viejo.
    void aNewerCatalogDoesNotOfferTheBackup()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const QString catalog = f.path(QStringLiteral("datos/c.sqlite"));
        const Backups backups(catalog);
        QTRY_COMPARE_WITH_TIMEOUT(backups.list().size(), 1, 15000);
        f.window.reset();
        f.library.reset();
        QList<Migration> newer = builtInMigrations();
        newer.append({ newer.last().version + 1, QStringLiteral("futuro"), { QStringLiteral("CREATE TABLE futuro (a TEXT) STRICT") } });
        Store::open(catalog, newer).reset();
        bool asked = false;
        f.start();
        f.window->requestRestore = [&](const QString &) { asked = true; };
        QTRY_COMPARE_WITH_TIMEOUT(f.errors.size(), 1, 15000);
        QVERIFY(f.errors.first().contains(QStringLiteral("más moderna")));
        QVERIFY(f.questions.isEmpty() && !asked);
    }

    // Si el catálogo no se puede abrir y hay una copia, se ofrece.
    void aDamagedCatalogOffersTheBackup()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const Backups backups(f.path(QStringLiteral("datos/c.sqlite")));
        QTRY_COMPARE_WITH_TIMEOUT(backups.list().size(), 1, 15000);
        f.damageCatalog();
        f.answer = false;
        f.start();
        QString wanted;
        f.window->requestRestore = [&](const QString &path) { wanted = path; };
        QTRY_COMPARE_WITH_TIMEOUT(f.questions.size(), 1, 15000);
        QVERIFY(wanted.isEmpty());
        f.window.reset();
        f.library.reset();
        backups.restore(backups.list().first().path);
        f.start();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
    }

    // Se exporta lo que se está viendo.
    void theVisibleListIsExported()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const QString path = f.path(QStringLiteral("lista.csv"));
        f.window->askSaveFile = [path] { return path; };
        f.window->searchBox()->setText(QStringLiteral("Ferrán"));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 2, 15000);
        const QList<QAction *> actions = f.window->findChildren<QAction *>();
        const auto it = std::find_if(actions.cbegin(), actions.cend(),
            [](QAction *a) { return a->text().startsWith(QStringLiteral("&Exportar")); });
        QVERIFY(it != actions.cend());
        (*it)->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(path), 15000);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray data = file.readAll();
        QCOMPARE(data.count('\n'), 3);
        QVERIFY(!data.contains("Albatros"));
        // Dentro de la colección, no.
        f.window->askSaveFile = [&f] { return f.path(QStringLiteral("libros/lista.csv")); };
        (*it)->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(f.errors.size(), 1, 15000);
        QVERIFY(!QFile::exists(f.path(QStringLiteral("libros/lista.csv"))));
    }

    // --- Elegir y actuar ---------------------------------------------------------------------

    // La ficha y los botones van siempre sobre el mismo libro, aunque el teclado esté en otro.
    void panelActsOnWhatItShows()
    {
        Fixture f;
        f.write(QStringLiteral("libros/Nadal, Eva - Mapa.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("libros/Ferrán, Julio - Norte.pdf"), "%PDF-1.4 x");
        f.startWithBooks(2);
        QListView *list = f.window->coverList();
        const auto m = [&](int r) { return f.window->model()->index(r, 0); };
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, list->visualRect(m(0)).center());
        QTRY_COMPARE(f.window->panel()->titleText(), QStringLiteral("Mapa"));
        ctrlClick(list, m(1));
        QVERIFY(f.window->panel()->isShowingSelection());
        ctrlClick(list, m(1)); // se quita, pero el teclado se queda ahí
        QTRY_COMPARE(f.window->panel()->workId(), f.window->model()->workId(0));
        QCOMPARE(f.window->chosenWork(), f.window->model()->workId(0));
        f.clickLink(QStringLiteral("confirmar"));
        QTRY_VERIFY(!bookOf(f, f.window->model()->workId(0)).incomplete);
        QVERIFY(bookOf(f, f.window->model()->workId(1)).incomplete);
    }

    // Se ha pulsado en otro y su ficha no ha llegado: lo que se pulse en la de antes no hace nada.
    void panelOfAnotherBookDoesNothing()
    {
        Fixture f;
        f.write(QStringLiteral("libros/Nadal, Eva - Mapa.pdf"), "%PDF-1.4");
        f.write(QStringLiteral("libros/Ferrán, Julio - Norte.pdf"), "%PDF-1.4 x");
        f.startWithBooks(2);
        f.chooseRow(0, QStringLiteral("Mapa"));
        const QList<qint64> all = f.window->model()->works();
        for (int i = 0; i < 4000; ++i)
            f.library->loadRows(all); // el hilo que responde, ocupado
        f.window->coverList()->selectionModel()->setCurrentIndex(
            f.window->model()->index(1, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        QCOMPARE(f.window->panel()->workId(), all[0]);
        f.clickLink(QStringLiteral("confirmar"));
        QTest::qWait(50);
        QTRY_COMPARE_WITH_TIMEOUT(f.window->panel()->workId(), all[1], 20000);
        QVERIFY(bookOf(f, all[0]).incomplete && bookOf(f, all[1]).incomplete);
        QVERIFY(f.undoText().isEmpty());
    }

    // Separar, con el teclado movido a otro libro, separa el elegido.
    void splitsTheChosenBook()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Norte/a.epub"), QStringLiteral("Alfa"), QStringLiteral("Ana Gil"));
        f.startWithBooks(4);
        const QList<qint64> all = f.window->model()->works();
        f.library->group({ { all[0], all[1] }, { all[2], all[3] } });
        QTRY_COMPARE(f.window->model()->rowCount(), 2);
        QListView *list = f.window->coverList();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualRect(f.window->model()->index(0, 0)).center());
        const qint64 chosen = f.window->model()->workId(0), other = f.window->model()->workId(1);
        QTRY_COMPARE(f.window->panel()->workId(), chosen);
        QTest::keyClick(list, Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(f.window->chosenWork(), chosen);
        QVERIFY(f.window->currentWork() != chosen);
        f.clickLink(QStringLiteral("separar"));
        QTRY_COMPARE(f.window->model()->rowCount(), 3);
        QCOMPARE(bookOf(f, chosen).files.size(), 1);
        QCOMPARE(bookOf(f, other).files.size(), 2);
    }

    // Un refresco, como los del escaneo, deja elegidos los mismos: ni uno menos, ni el que se había quitado.
    void refreshKeepsTheSelection()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QListView *list = f.window->coverList();
        const auto m = [&](int r) { return f.window->model()->index(r, 0); };
        QTest::mouseClick(list->viewport(), Qt::LeftButton, {}, list->visualRect(m(0)).center());
        ctrlClick(list, m(1));
        ctrlClick(list, m(2));
        ctrlClick(list, m(2));
        const QList<qint64> chosen = f.window->selectedWorks();
        QCOMPARE(chosen.size(), 2);
        f.book(QStringLiteral("Norte/a.epub"), QStringLiteral("Aaa"), QStringLiteral("Ana Gil"));
        f.action(QStringLiteral("Actualizar"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 4, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!f.library->isScanning(), 15000);
        QTest::qWait(100);
        QList<qint64> after = f.window->selectedWorks();
        std::sort(after.begin(), after.end());
        QList<qint64> before = chosen;
        std::sort(before.begin(), before.end());
        QCOMPARE(after, before);
        QVERIFY(f.window->panel()->isShowingSelection());
        // Y si no hay ninguno elegido, no se elige solo aquel en el que está el teclado.
        list->selectionModel()->clearSelection();
        emit f.library->collectionsChanged();
        QTest::qWait(300);
        QVERIFY(f.window->selectedWorks().isEmpty());
    }

    // El cambio llega cuando ya se ha elegido otra cosa: se queda lo elegido.
    void aLateChangeDoesNotMoveTheSelection()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.chooseRow(0, albatros);
        f.window->panel()->editButton()->click();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        dialog->publisherEdit()->setText(QStringLiteral("Ediciones Inventadas"));
        for (int i = 0; i < 400; ++i)
            f.library->loadDuplicates(); // el hilo lento, ocupado
        dialog->accept();
        f.select({ 1, 2 });
        const QList<qint64> chosen = f.window->selectedWorks();
        QTRY_VERIFY_WITH_TIMEOUT(!f.undoText().isEmpty(), 20000);
        QTest::qWait(300);
        QCOMPARE(f.window->selectedWorks(), chosen);
    }

    // Mantener Control+Z no deshace todo lo hecho.
    void heldUndoUndoesOnce()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        for (int i = 0; i < 5; ++i) {
            BookEdit e;
            e.publisher = QStringLiteral("Editorial %1").arg(i);
            f.library->edit({ f.window->model()->workId(0) }, e);
        }
        QTRY_COMPARE(bookOf(f, f.window->model()->workId(0)).publisher, QStringLiteral("Editorial 4"));
        QTRY_VERIFY(!f.undoText().isEmpty());
        QTest::qWait(300);
        // Muchas pulsaciones antes de que llegue la respuesta: es la misma operación.
        for (int i = 0; i < 4; ++i)
            f.undo();
        QTRY_COMPARE(bookOf(f, f.window->model()->workId(0)).publisher, QStringLiteral("Editorial 3"));
        QTest::qWait(300);
        QCOMPARE(bookOf(f, f.window->model()->workId(0)).publisher, QStringLiteral("Editorial 3"));
        for (QAction *a : f.window->findChildren<QAction *>()) {
            if (QString(a->text()).remove(QLatin1Char('&')).startsWith(QStringLiteral("Deshacer")))
                QVERIFY(!a->autoRepeat());
        }
    }

    // Deshacer y rehacer, por el menú y por el enlace de la barra.
    void redo()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QAction *redo = nullptr;
        for (QAction *a : f.window->findChildren<QAction *>()) {
            if (QString(a->text()).remove(QLatin1Char('&')).startsWith(QStringLiteral("Rehacer")))
                redo = a;
        }
        QVERIFY(redo);
        QVERIFY(!redo->isEnabled() && !redo->autoRepeat());
        const qint64 id = f.window->model()->workId(0);
        BookEdit e;
        e.publisher = QStringLiteral("Una & otra");
        f.library->edit({ id }, e);
        QTRY_VERIFY(!f.undoText().isEmpty());
        QVERIFY(!redo->isEnabled());
        f.undo();
        QTRY_VERIFY(redo->isEnabled());
        QCOMPARE(bookOf(f, id).publisher, QString());
        QVERIFY(redo->text().contains(QStringLiteral("Albatros")));
        // Deshecho lo único que había, la barra sigue diciéndolo, con el enlace para rehacerlo.
        QLabel *link = f.window->scanBar()->undoLabel();
        QTRY_VERIFY(link->text().startsWith(QStringLiteral("Deshecho")) && link->text().contains(QStringLiteral("href=\"rehacer\"")));
        // Varias pulsaciones antes de que llegue la respuesta son una.
        for (int i = 0; i < 3; ++i)
            redo->trigger();
        QTRY_COMPARE(bookOf(f, id).publisher, *e.publisher);
        QTRY_VERIFY(!f.undoText().isEmpty() && !redo->isEnabled());
        QTRY_VERIFY(link->text().contains(QStringLiteral("href=\"deshacer\"")));
        // Con el enlace.
        emit link->linkActivated(QStringLiteral("deshacer"));
        QTRY_VERIFY(redo->isEnabled());
        QCOMPARE(bookOf(f, id).publisher, QString());
        emit link->linkActivated(QStringLiteral("rehacer"));
        QTRY_COMPARE(bookOf(f, id).publisher, *e.publisher);
        // Hecha otra cosa, ya no se puede.
        QTRY_VERIFY(!f.undoText().isEmpty());
        f.undo();
        QTRY_VERIFY(redo->isEnabled());
        e.publisher = QStringLiteral("Otra");
        f.library->edit({ id }, e);
        QTRY_VERIFY(!redo->isEnabled());
        QCOMPARE(redo->text().remove(QLatin1Char('&')), QStringLiteral("Rehacer"));
    }

    // Con varias cosas por rehacer, pulsar muchas veces de golpe rehace una: la que se veía.
    void redoIsOneAtATime()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const qint64 id = f.window->model()->workId(0);
        for (int i = 1; i <= 3; ++i) {
            BookEdit e;
            e.publisher = QStringLiteral("Editorial %1").arg(i);
            f.library->edit({ id }, e);
        }
        QTRY_COMPARE(bookOf(f, id).publisher, QStringLiteral("Editorial 3"));
        for (int i = 2; i >= 0; --i) {
            QTRY_VERIFY(!f.undoText().isEmpty());
            QTest::qWait(150);
            f.undo();
            QTRY_COMPARE(bookOf(f, id).publisher, i ? QStringLiteral("Editorial %1").arg(i) : QString());
        }
        QLabel *link = f.window->scanBar()->undoLabel();
        QTRY_VERIFY(f.undoText().isEmpty() && link->text().contains(QStringLiteral("rehacer")));
        QTest::qWait(150);
        for (int i = 0; i < 4; ++i)
            emit link->linkActivated(QStringLiteral("rehacer"));
        QTRY_COMPARE(bookOf(f, id).publisher, QStringLiteral("Editorial 1"));
        QTest::qWait(300);
        QCOMPARE(bookOf(f, id).publisher, QStringLiteral("Editorial 1"));
    }

    // Una búsqueda guardada, deshecha y rehecha, va y viene del panel.
    void redoOfASavedSearch()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window->askText = [](const QString &, const QString &) { return QStringLiteral("Faros"); };
        f.window->searchBox()->setText(QStringLiteral("faro"));
        f.action(QStringLiteral("Guardar esta búsqueda…"))->trigger();
        QTRY_COMPARE(f.window->filters()->savedSearches().size(), 1);
        QTRY_VERIFY(!f.undoText().isEmpty());
        f.undo();
        QTRY_VERIFY(f.window->filters()->savedSearches().isEmpty());
        QLabel *link = f.window->scanBar()->undoLabel();
        QTRY_VERIFY(link->text().contains(QStringLiteral("rehacer")));
        QTRY_VERIFY(f.undoText().isEmpty());
        emit link->linkActivated(QStringLiteral("rehacer"));
        QTRY_COMPARE(f.window->filters()->savedSearches().size(), 1);
    }

    // Al quitar la última colección no queda ni lo de deshacer ni lo de rehacer.
    void removingForgetsTheBar()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("otros/Gil, Ana - Privado.txt"), "x");
        f.startWithBooks(3);
        f.folder = f.path(QStringLiteral("otros"));
        f.action(QStringLiteral("Añadir carpeta…"))->trigger();
        QTRY_COMPARE(f.window->model()->rowCount(), 4);
        QTRY_VERIFY(!f.library->isScanning());
        BookEdit e;
        e.publisher = QStringLiteral("x");
        f.library->edit({ f.window->model()->workId(0) }, e);
        QTRY_VERIFY(!f.undoText().isEmpty());
        f.undo();
        QTRY_VERIFY(f.window->scanBar()->undoLabel()->text().contains(QStringLiteral("rehacer")));
        QTreeWidget *tree = f.window->filters()->tree();
        tree->setCurrentItem(tree->topLevelItem(1));
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QTRY_COMPARE(tree->topLevelItemCount(), 2);
        QTRY_VERIFY(f.window->scanBar()->undoLabel()->text().isEmpty());
    }

    // Agrupar muchos de golpe es casi siempre un despiste.
    void groupingManyIsAsked()
    {
        Fixture f;
        for (int i = 0; i < 12; ++i)
            f.book(QStringLiteral("%1.epub").arg(i), QStringLiteral("Libro %1").arg(i, 2, 10, QLatin1Char('0')), QStringLiteral("Ana Gil"));
        f.startWithBooks(12);
        f.window->coverList()->selectAll();
        f.answer = false;
        f.action(QStringLiteral("Agrupar: son el mismo libro"))->trigger();
        QCOMPARE(f.questions.size(), 1);
        QTest::qWait(200);
        QCOMPARE(f.window->model()->rowCount(), 12);
        f.answer = true;
        f.action(QStringLiteral("Agrupar: son el mismo libro"))->trigger();
        QTRY_COMPARE(f.window->model()->rowCount(), 1);
    }

    // Escribir una letra en la lista no pide los datos de todos los libros.
    void typingInTheListDoesNotSearchIt()
    {
        Fixture f;
        for (int i = 0; i < 300; ++i)
            f.write(QStringLiteral("libros/Nadal, Eva - Viaje %1.txt").arg(i, 3, 10, QLatin1Char('0')), "hola");
        f.startWithBooks(300);
        f.select({ 0 });
        QTest::qWait(200);
        SignalRecorder rows(f.library.get(), &Library::rowsReady);
        f.window->coverList()->setFocus();
        QTest::keyClick(f.window->coverList(), Qt::Key_Z);
        f.window->setCoverView(false);
        QTest::keyClick(f.window->table(), Qt::Key_Z);
        QTest::qWait(300);
        int asked = 0;
        for (const auto &signal : rows.all())
            asked += int(std::get<0>(signal).size());
        QVERIFY2(asked < 200, qPrintable(QString::number(asked)));
    }

    // --- Los repetidos, desde la ficha --------------------------------------------------------

    void duplicatesFromTheCardSayWhy()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const QList<qint64> w = f.window->model()->works();
        BookEdit e;
        e.isbn = QStringLiteral("0-306-40615-2");
        f.library->edit(w, e);
        f.library->reject({ { w[1], w[2] } });
        QTRY_VERIFY(!f.undoText().isEmpty() && bookOf(f, w[0]).duplicates.size() == 2);
        QTest::qWait(300);
        f.select({ f.window->model()->rowOf(w[0]) });
        QTRY_COMPARE(f.window->panel()->workId(), w[0]);
        QTRY_VERIFY(f.window->panel()->book()->duplicates.size() == 2);
        f.clickLink(QStringLiteral("repetidos"));
        auto *dialog = f.dialog<DuplicatesDialog>();
        QVERIFY(dialog);
        // Con el mismo ISBN y otro título no se da por seguro, y los que no son el mismo no van juntos.
        QCOMPARE(dialog->model()->checkedCount(), 0);
        QCOMPARE(dialog->model()->index(0, 2).data().toString(), QStringLiteral("Mismo ISBN, pero con otro título o autor"));
        for (int i = 0; i < dialog->model()->rowCount(); ++i) {
            const QList<qint64> ids = dialog->model()->group(i).workIds;
            QVERIFY(ids.contains(w[0]));
            QVERIFY(!(ids.contains(w[1]) && ids.contains(w[2])));
        }
    }

    // Los que sí son el mismo, marcados y diciendo por qué.
    void sureDuplicatesFromTheCard()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Sur/otra.epub"), faro, QStringLiteral("Julio Ferrán"));
        f.startWithBooks(4);
        f.chooseRow(1, faro);
        QTRY_VERIFY(f.window->panel()->book()->duplicates.size() == 1);
        f.clickLink(QStringLiteral("repetidos"));
        auto *dialog = f.dialog<DuplicatesDialog>();
        QVERIFY(dialog);
        QCOMPARE(dialog->model()->checkedCount(), 1);
        QCOMPARE(dialog->model()->index(0, 2).data().toString(), QStringLiteral("Ficheros idénticos"));
    }

    void groupingNothingLeavesNoMessage()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Sur/otra.epub"), faro, QStringLiteral("Julio Ferrán"));
        f.startWithBooks(4);
        QTRY_VERIFY(f.window->scanBar()->duplicatesLabel()->isVisible());
        f.action(QStringLiteral("Libros repetidos…"))->trigger();
        auto *dialog = f.dialog<DuplicatesDialog>();
        QVERIFY(dialog);
        f.library->group(dialog->model()->checkedGroups()); // otro lo agrupa antes
        QTRY_VERIFY(!f.undoText().isEmpty());
        dialog->groupButton()->click();
        QTRY_VERIFY(!f.window->scanBar()->undoLabel()->text().contains(QStringLiteral("Agrupando")));
    }

    // --- Portadas -----------------------------------------------------------------------------

    static QByteArray coverEpub(const QColor &color, const QString &title, const QSize &size = { 200, 300 })
    {
        QImage image(size, QImage::Format_RGB32);
        image.fill(color);
        QByteArray data;
        QBuffer buffer(&data);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        EpubOptions o;
        o.metadata = "<dc:title>" + title.toUtf8() + "</dc:title><dc:creator>Ana</dc:creator><meta name=\"cover\" content=\"c\"/>";
        o.manifest = "<item id=\"c\" href=\"img/portada.jpg\" media-type=\"image/png\"/>";
        o.cover = data;
        o.padding = color.name().toUtf8() + QByteArray(color.red(), 'x');
        return makeEpub(o);
    }

    static bool isColor(const QPixmap &pixmap, const QColor &color)
    {
        if (pixmap.isNull())
            return false;
        const QColor c = pixmap.toImage().pixelColor(pixmap.width() / 2, pixmap.height() / 2);
        return std::abs(c.red() - color.red()) < 12 && std::abs(c.blue() - color.blue()) < 12;
    }

    // El número de un libro que ya no está puede tocarle a otro: su portada, no.
    void coverIsNotInherited()
    {
        Fixture f;
        f.write(QStringLiteral("libros/a.epub"), coverEpub(Qt::red, QStringLiteral("Rojo")));
        f.write(QStringLiteral("otros/b.epub"), coverEpub(Qt::blue, QStringLiteral("Azul")));
        f.startWithBooks(1);
        const auto cover = [&] { return f.window->model()->index(0, 0).data(BookModel::CoverRole).value<QPixmap>(); };
        QTRY_VERIFY(isColor(cover(), Qt::red));
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QTRY_VERIFY(f.window->isWelcomeShown());
        f.folder = f.path(QStringLiteral("otros"));
        f.window->welcomeButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(f.titles(), QStringList { QStringLiteral("Azul") }, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(isColor(cover(), Qt::blue), 15000);
    }

    // Si el fichero cambia, la portada también: en la lista y en la ficha.
    void coverFollowsTheFile()
    {
        Fixture f;
        f.write(QStringLiteral("libros/a.epub"), coverEpub(Qt::red, QStringLiteral("Libro")));
        f.startWithBooks(1);
        const auto cover = [&] { return f.window->model()->index(0, 0).data(BookModel::CoverRole).value<QPixmap>(); };
        QTRY_VERIFY(isColor(cover(), Qt::red));
        f.chooseRow(0, QStringLiteral("Libro"));
        const auto panelShows = [&](const QColor &color) {
            const QImage shot = f.window->panel()->grab().toImage();
            int count = 0;
            for (int y = 0; y < shot.height(); y += 4) {
                for (int x = 0; x < shot.width(); x += 4) {
                    const QColor c = shot.pixelColor(x, y);
                    count += std::abs(c.red() - color.red()) < 12 && std::abs(c.green() - color.green()) < 12
                            && std::abs(c.blue() - color.blue()) < 12;
                }
            }
            return count > 100;
        };
        QTRY_VERIFY(panelShows(Qt::red));
        f.window->setCoverView(false); // que no la pida también la lista
        f.write(QStringLiteral("libros/a.epub"), coverEpub(Qt::blue, QStringLiteral("Libro")));
        QFile file(f.path(QStringLiteral("libros/a.epub")));
        QVERIFY(file.open(QIODevice::ReadWrite));
        file.setFileTime(QDateTime::currentDateTime().addSecs(60), QFileDevice::FileModificationTime);
        file.close();
        f.action(QStringLiteral("Actualizar"))->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(panelShows(Qt::blue), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(isColor(cover(), Qt::blue), 15000);
    }

    // Con las portadas pequeñas no se guardan las grandes: en una pantalla de las de ahora no cabrían.
    void smallCoversAreKeptSmall()
    {
        Fixture f;
        f.write(QStringLiteral("libros/a.epub"), coverEpub(Qt::red, QStringLiteral("Rojo")));
        f.startWithBooks(1);
        // Un modelo aparte: al de la ventana le pone ella la altura, cuando se recoloca.
        BookModel model(*f.library, *f.covers);
        model.setResults(f.window->model()->works());
        const auto height = [&] { return model.index(0, 0).data(BookModel::CoverRole).value<QPixmap>().height(); };
        model.setCoverHeight(60);
        QTRY_COMPARE(height(), 90);
        model.setCoverHeight(170);
        QTRY_COMPARE(height(), 180);
        model.setCoverHeight(400);
        QTRY_COMPARE(height(), 300);
        // Una de más resolución: lo justo para el tamaño al que se ve.
        f.write(QStringLiteral("libros/b.epub"), coverEpub(Qt::blue, QStringLiteral("Azul"), { 1000, 1500 }));
        f.action(QStringLiteral("Actualizar"))->trigger();
        TRY_TITLES(QStringLiteral("Azul"), QStringLiteral("Rojo"));
        model.setResults({ f.window->model()->workId(0) });
        for (const auto &[wanted, kept] : { std::pair(300, 360), std::pair(500, 540), std::pair(700, 720), std::pair(170, 180) }) {
            model.setCoverHeight(wanted);
            QTRY_COMPARE(height(), kept);
        }
        model.setResults({ f.window->model()->workId(1) });
        model.setCoverHeight(400);
        QTRY_COMPARE(height(), 300);
        QVERIFY(isColor(model.index(0, 0).data(BookModel::CoverRole).value<QPixmap>(), Qt::red));
    }

    // --- Filtros y búsquedas guardadas ----------------------------------------------------------

    void aFilterThatVanishesSearchesAgain()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        BookEdit e;
        e.language = QStringLiteral("pt");
        const qint64 id = f.window->model()->workId(0);
        f.library->edit({ id }, e);
        QComboBox *box = f.window->filters()->languageBox();
        QTRY_VERIFY(box->findData(QStringLiteral("pt")) > 0);
        box->setCurrentIndex(box->findData(QStringLiteral("pt")));
        QTRY_COMPARE(f.window->model()->rowCount(), 1);
        e.language = QStringLiteral("es");
        f.library->edit({ id }, e);
        QTRY_VERIFY(!f.window->filters()->hasFilter());
        QTRY_COMPARE(f.window->model()->rowCount(), 3);
    }

    void savedSearchOfAnotherCollection()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("otros/Gil, Ana - Privado.txt"), "x");
        f.startWithBooks(3);
        QTreeWidget *tree = f.window->filters()->tree();
        tree->setCurrentItem(tree->topLevelItem(1));
        f.window->askText = [](const QString &, const QString &) { return QStringLiteral("Mis novelas"); };
        f.action(QStringLiteral("Guardar esta búsqueda…"))->trigger();
        QTRY_COMPARE(tree->topLevelItemCount(), 3);
        // Mientras está, la encuentra.
        tree->setCurrentItem(tree->topLevelItem(2)->child(0));
        QTRY_VERIFY(f.window->filters()->filter().collectionId.has_value());
        QVERIFY(f.errors.isEmpty());
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QTRY_VERIFY(f.window->isWelcomeShown());
        f.folder = f.path(QStringLiteral("otros"));
        f.window->welcomeButton()->click();
        QTRY_COMPARE(f.window->model()->rowCount(), 1);
        QTRY_VERIFY(!f.library->isScanning());
        QTRY_COMPARE(tree->topLevelItemCount(), 3);
        QTest::qWait(300);
        // La de ahora tiene su número, pero no es ella.
        tree->setCurrentItem(tree->topLevelItem(2)->child(0));
        QTRY_COMPARE(f.errors.size(), 1);
        QVERIFY(f.errors.first().contains(QStringLiteral("«libros»")));
        QVERIFY(!f.window->filters()->filter().collectionId.has_value());
    }

    void savingOverAnotherIsAsked()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.window->askText = [](const QString &, const QString &) { return QStringLiteral("De faros"); };
        f.window->searchBox()->setText(QStringLiteral("faro"));
        f.action(QStringLiteral("Guardar esta búsqueda…"))->trigger();
        QTRY_COMPARE(f.window->filters()->savedSearches().size(), 1);
        const QString before = f.window->filters()->savedSearches().first().data;
        f.window->searchBox()->setText(QStringLiteral("goleta"));
        f.answer = false;
        f.action(QStringLiteral("Guardar esta búsqueda…"))->trigger();
        QCOMPARE(f.questions.size(), 1);
        QTest::qWait(200);
        QCOMPARE(f.window->filters()->savedSearches().first().data, before);
    }

    // Durante el escaneo el panel se rellena cada poco: no puede quitar lo que se está escribiendo.
    void refreshingDoesNotDisturbTheFilters()
    {
        Fixture f;
        for (int i = 0; i < 39; ++i)
            f.book(QStringLiteral("Carpeta %1/a.epub").arg(i, 2, 10, QLatin1Char('0')), QStringLiteral("Libro %1").arg(i), QStringLiteral("Ana"));
        f.startWithBooks(39);
        BookEdit e;
        e.addTags = { QStringLiteral("Aventuras") };
        f.library->edit({ f.window->model()->workId(0) }, e);
        QComboBox *tag = f.window->filters()->tagBox();
        QTRY_VERIFY(tag->findText(QStringLiteral("Aventuras")) > 0);
        f.window->activateWindow();
        tag->lineEdit()->setFocus();
        tag->lineEdit()->selectAll();
        QTest::keyClicks(tag->lineEdit(), QStringLiteral("xyz"));
        const QString written = tag->currentText();
        QTreeWidget *tree = f.window->filters()->tree();
        tree->verticalScrollBar()->setValue(tree->verticalScrollBar()->maximum());
        const int scroll = tree->verticalScrollBar()->value();
        QVERIFY(scroll > 0);
        e.addTags = { QStringLiteral("Mar") };
        f.library->edit({ f.window->model()->workId(1) }, e); // para que las etiquetas sean otras
        QTRY_COMPARE(bookOf(f, f.window->model()->workId(1)).tags.size(), 1);
        QTest::qWait(400);
        if (tag->lineEdit()->hasFocus()) // sin ventanas de verdad, el foco no siempre llega
            QCOMPARE(tag->currentText(), written);
        QCOMPARE(tree->verticalScrollBar()->value(), scroll);
    }

    // Tras quitar una colección, la que queda no se da por elegida.
    void removingTwiceDoesNotTakeTheOther()
    {
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("otros/Gil, Ana - Privado.txt"), "x");
        f.startWithBooks(3);
        f.folder = f.path(QStringLiteral("otros"));
        f.action(QStringLiteral("Añadir carpeta…"))->trigger();
        QTRY_COMPARE(f.window->model()->rowCount(), 4);
        QTRY_VERIFY(!f.library->isScanning());
        QTreeWidget *tree = f.window->filters()->tree();
        QTRY_COMPARE(tree->topLevelItemCount(), 3);
        QTest::qWait(300);
        tree->setCurrentItem(tree->topLevelItem(1));
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QTRY_COMPARE(tree->topLevelItemCount(), 2);
        f.questions.clear();
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QVERIFY(f.questions.isEmpty());
        // Eligiéndola, sí.
        tree->setCurrentItem(tree->topLevelItem(1));
        f.answer = false;
        f.action(QStringLiteral("Quitar la colección…"))->trigger();
        QCOMPARE(f.questions.size(), 1);
    }

    // Una búsqueda pedida a la vez que llega un cambio no deja los datos viejos.
    void searchingWhileAChangeArrives()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const qint64 id = f.window->model()->workId(1);
        BookEdit e;
        e.title = QStringLiteral("El faro corregido");
        connect(f.library.get(), &Library::changed, f.window.get(), [&] { f.window->orderBox()->setCurrentIndex(1); });
        f.library->edit({ id }, e);
        QTRY_VERIFY(f.titles().contains(*e.title));
    }

    // --- Textos que vienen de los libros -----------------------------------------------------------

    void namesAreNotMarkup()
    {
        Fixture f;
        f.book(QStringLiteral("x.epub"), QStringLiteral("<b>Ojo</b> & más"), QStringLiteral("AT&T"));
        f.startWithBooks(1);
        QTRY_VERIFY(f.window->model()->index(0, 0).data(Qt::ToolTipRole).toString().contains(QStringLiteral("&lt;b&gt;Ojo")));
        f.select({ 0 });
        QTRY_COMPARE(f.window->panel()->titleText(), QStringLiteral("<b>Ojo</b> & más"));
        f.window->filters()->filterBySeries({ 1, QStringLiteral("AT&T") });
        bool found = false;
        for (const QToolButton *chip : f.window->filters()->findChildren<QToolButton *>())
            found = found || chip->text().contains(QStringLiteral("AT&&T"));
        QVERIFY(found);
        BookEdit e;
        e.publisher = QStringLiteral("x");
        f.library->edit({ f.window->model()->workId(0) }, e);
        QTRY_VERIFY(f.undoText().contains(QStringLiteral("&& más")));
    }

    // Una palabra larguísima no ensancha la ventana.
    void longWordsDoNotWidenTheWindow()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.chooseRow(1, faro);
        QTest::qWait(100);
        const int width = f.window->panel()->minimumWidth();
        BookEdit e;
        e.description = QStringLiteral("Más en https://ejemplo.invalid/") + QString(300, QLatin1Char('a'));
        e.title = QString(300, QLatin1Char('b'));
        f.library->edit({ f.window->chosenWork() }, e);
        QTRY_COMPARE(f.window->panel()->titleText(), *e.title);
        QTest::qWait(200);
        QVERIFY2(f.window->panel()->minimumWidth() < width * 2, qPrintable(QString::number(f.window->panel()->minimumWidth())));
        // Y una descripción enorme se enseña recortada, sin parar la ventana.
        e.description = QStringLiteral("Una descripción muy larga. ").repeated(100000);
        f.library->edit({ f.window->chosenWork() }, e);
        QElapsedTimer timer;
        timer.start();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->panel()->book() && f.window->panel()->book()->description.size() > 1000000, 15000);
        for (const QLabel *label : f.window->panel()->findChildren<QLabel *>())
            QVERIFY(label->text().size() < 20000);
    }

    void translatorsAreNotAuthors()
    {
        Fixture f;
        EpubOptions o;
        o.metadata = "<dc:title>Faro</dc:title><dc:creator>Julio Ferrán</dc:creator><dc:contributor opf:role='trl'>Eva Nadal</dc:contributor>";
        f.write(QStringLiteral("libros/a.epub"), makeEpub(o));
        f.startWithBooks(1);
        f.select({ 0 });
        QTRY_COMPARE(f.window->panel()->titleText(), QStringLiteral("Faro"));
        const BookView book = *f.window->panel()->book();
        QCOMPARE(book.authors, (QStringList { QStringLiteral("Julio Ferrán"), QStringLiteral("Eva Nadal (traductor)") }));
        QCOMPARE(book.people[1].name, QStringLiteral("Eva Nadal"));
        f.window->panel()->editButton()->click();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        QCOMPARE(dialog->authorsEdit()->text(), QStringLiteral("Julio Ferrán"));
    }

    // --- Lo demás -----------------------------------------------------------------------------------

    // Los problemas, de uno en uno.
    void problemsAreNotStacked()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        int depth = 0, deepest = 0, shown = 0;
        f.window->showError = [&](const QString &) {
            ++depth;
            ++shown;
            deepest = std::max(deepest, depth);
            QTest::qWait(50);
            --depth;
        };
        QTimer::singleShot(0, f.library.get(), [&] {
            // Como llegan de los otros hilos: cada uno en su turno.
            for (int i = 0; i < 4; ++i)
                QMetaObject::invokeMethod(f.library.get(), [&] { emit f.library->problem(QStringLiteral("igual")); }, Qt::QueuedConnection);
        });
        QTimer::singleShot(20, f.library.get(), [&] { emit f.library->problem(QStringLiteral("otro")); });
        QTRY_COMPARE(shown, 2);
        QTest::qWait(100);
        QCOMPARE(shown, 2);
        QCOMPARE(deepest, 1);
    }

    // Unir dos autores con un nombre nuevo es una sola operación: se deshace de una vez.
    void mergingWithANewNameIsOneStep()
    {
        Fixture f;
        f.threeBooks();
        f.book(QStringLiteral("Sur/mal.epub"), QStringLiteral("Mareas"), QStringLiteral("Jullio Ferrán"));
        f.startWithBooks(4);
        f.action(QStringLiteral("Autores…"))->trigger();
        auto *dialog = f.dialog<AuthorsDialog>();
        QVERIFY(dialog);
        QTRY_COMPARE(dialog->model()->rowCount(), 3);
        dialog->similarBox()->setChecked(true);
        dialog->view()->selectAll();
        dialog->askName = [](const QStringList &, const QString &) { return QStringLiteral("Julio C. Ferrán"); };
        dialog->mergeButton()->click();
        QTRY_VERIFY(!f.undoText().isEmpty());
        auto store = Store::open(f.path(QStringLiteral("datos/c.sqlite")));
        QCOMPARE(store->authors().size(), 2);
        QTest::qWait(200);
        f.undo();
        QTRY_COMPARE(store->authors().size(), 3);
        QTRY_VERIFY(f.undoText().isEmpty());
    }

    // Al cambiar el tema, los recuentos del panel cambian de color con lo demás.
    void themeChange()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const QPalette before = QApplication::palette();
        QPalette dark = before;
        dark.setColor(QPalette::PlaceholderText, QColor(1, 200, 3));
        f.window->filters()->setPalette(dark);
        QTreeWidgetItem *item = f.window->filters()->tree()->topLevelItem(0);
        QCOMPARE(item->foreground(1).color().rgb(), QColor(1, 200, 3).rgb());
    }

    void fromTheListToTheCovers()
    {
        Fixture f;
        for (int i = 0; i < 300; ++i)
            f.write(QStringLiteral("libros/Nadal, Eva - Viaje %1.txt").arg(i, 3, 10, QLatin1Char('0')), "hola");
        f.startWithBooks(300);
        f.window->setCoverView(false);
        QTableView *table = f.window->table();
        table->scrollTo(f.window->model()->index(200, 0));
        QTest::qWait(100);
        QTest::mouseClick(table->viewport(), Qt::LeftButton, {}, table->visualRect(f.window->model()->index(200, 1)).center());
        QCOMPARE(f.window->selectedWorks().size(), 1);
        f.window->setCoverView(true);
        QListView *list = f.window->coverList();
        QVERIFY(settles([&] { return list->viewport()->rect().intersects(list->visualRect(f.window->model()->index(200, 0))); }));
        QTest::keyClick(list, Qt::Key_Right);
        QCOMPARE(list->currentIndex().row(), 201);
    }

    // El libro que se miraba sigue a la vista al ir a las portadas aunque la ventana haya cambiado de tamaño
    // mientras tanto, y también al cambiarla con las portadas puestas.
    void resizingKeepsThePlace()
    {
        Fixture f;
        for (int i = 0; i < 300; ++i)
            f.write(QStringLiteral("libros/Nadal, Eva - Viaje %1.txt").arg(i, 3, 10, QLatin1Char('0')), "hola");
        f.startWithBooks(300);
        QListView *list = f.window->coverList();
        const auto visible = [&](int row) {
            return list->viewport()->rect().intersects(list->visualRect(f.window->model()->index(row, 0)));
        };
        for (const QSize size : { QSize(1400, 600), QSize(1000, 900), QSize(1250, 500) }) {
            f.window->setCoverView(false);
            QTest::qWait(50);
            f.window->resize(size);
            QTest::qWait(50);
            f.window->table()->scrollTo(f.window->model()->index(200, 0));
            QTest::mouseClick(f.window->table()->viewport(), Qt::LeftButton, {},
                f.window->table()->visualRect(f.window->model()->index(200, 1)).center());
            QCOMPARE(f.window->selectedWorks().size(), 1);
            f.window->setCoverView(true);
            QVERIFY2(settles([&] { return visible(200); }), qPrintable(QStringLiteral("a las portadas, %1").arg(size.width())));
        }
        for (const QSize size : { QSize(1600, 700), QSize(950, 700), QSize(1300, 1000), QSize(1100, 420) }) {
            f.window->resize(size);
            QVERIFY2(settles([&] { return visible(200); }), qPrintable(QStringLiteral("con las portadas, %1").arg(size.width())));
        }
    }

    // Con cualquier letra, los botones de corregir están en la pantalla.
    void theEditorFits_data()
    {
        QTest::addColumn<int>("points");
        for (const int points : { 9, 18, 32 })
            QTest::addRow("%d", points) << points;
    }

    void theEditorFits()
    {
        QFETCH(int, points);
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const QFont before = QApplication::font();
        QFont font = before;
        font.setPointSize(points);
        QApplication::setFont(font);
        f.chooseRow(1, faro);
        f.window->panel()->editButton()->click();
        auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        const QSize screen = dialog->screen()->availableSize();
        QApplication::setFont(before);
        QVERIFY2(dialog->height() <= screen.height(), qPrintable(QString::number(dialog->height())));
        QVERIFY(dialog->minimumSizeHint().height() <= screen.height());
        for (const QPushButton *button : dialog->findChildren<QPushButton *>()) {
            if (button->isVisible())
                QVERIFY(dialog->rect().contains(QRect(button->mapTo(dialog, QPoint()), button->size())));
        }
    }

    void damagedSettings()
    {
        for (const QByteArray &ini : { QByteArray("letra=5000\n"), QByteArray("letra=-4\n"), QByteArray("letra=1\n"),
                 QByteArray("letra=x\norden=99\ntamano_portadas=abc\nventana=@ByteArray(basura)\npaneles=@ByteArray(basura)\nportadas=quiza\n") }) {
            Fixture f;
            f.threeBooks();
            f.write(QStringLiteral("ajustes.ini"), "[General]\n" + ini);
            f.start();
            QTRY_VERIFY(f.window->isWelcomeShown());
            QVERIFY(QApplication::font().pointSize() >= 7 && QApplication::font().pointSize() <= 32);
            f.settings->setFontSize(0);
            f.start(); // que las demás pruebas no hereden la letra
            QTRY_VERIFY(f.window->isWelcomeShown());
        }
    }

    // Cada atajo de los que se ven a la vez es de una sola cosa, en todos los idiomas.
    void mnemonicsDoNotClash_data()
    {
        QTest::addColumn<QString>("language");
        for (const InterfaceLanguage &l : interfaceLanguages())
            QTest::newRow(qPrintable(l.code)) << l.code;
    }

    void mnemonicsDoNotClash()
    {
        QFETCH(QString, language);
        QTranslator translator;
        QVERIFY(language == QLatin1String("es") || translator.load(QStringLiteral(QM_DIR "/libros_%1.qm").arg(language)));
        if (language != QLatin1String("es"))
            QApplication::installTranslator(&translator);
        {
            Fixture f;
            f.threeBooks();
            f.start();
            QTRY_VERIFY_WITH_TIMEOUT(f.window->isWelcomeShown(), 15000);
            f.window->welcomeButton()->click();
            QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 3, 15000);
            QTRY_VERIFY_WITH_TIMEOUT(!f.library->isScanning(), 15000);
            const auto check = [](const QStringList &texts) {
                QMap<QChar, QString> used;
                for (const QString &text : texts) {
                    for (qsizetype i = 0; i + 1 < text.size(); ++i) {
                        if (text[i] != QLatin1Char('&'))
                            continue;
                        const QChar c = text[++i].toLower();
                        if (c == QLatin1Char('&'))
                            continue;
                        QVERIFY2(!used.contains(c), qPrintable(used.value(c) + QStringLiteral(" / ") + text));
                        used.insert(c, text);
                    }
                }
            };
            for (const bool many : { false, true }) {
                f.select(many ? QList<int> { 0, 1 } : QList<int> { 0 });
                QTRY_VERIFY(many ? f.window->panel()->isShowingSelection() : f.window->panel()->workId() != 0);
                QStringList texts;
                for (const QAction *menu : f.window->menuBar()->actions())
                    texts << menu->text();
                for (const QPushButton *button : f.window->findChildren<QPushButton *>()) {
                    if (button->isVisible())
                        texts << button->text();
                }
                for (const QLabel *label : f.window->findChildren<QLabel *>()) {
                    if (label->isVisible() && label->buddy())
                        texts << label->text();
                }
                check(texts);
                if (QTest::currentTestFailed())
                    return;
            }
            for (const QAction *menu : f.window->menuBar()->actions()) {
                QStringList texts;
                for (const QAction *action : menu->menu()->actions())
                    texts << action->text();
                check(texts);
                if (QTest::currentTestFailed())
                    return;
            }
        }
        QApplication::removeTranslator(&translator);
    }

    void languageOfTheWindow()
    {
        const auto chosen = [](const char *setting, const char *system) {
            return interfaceLanguage(QLatin1String(setting), QLatin1String(system)).code;
        };
        QCOMPARE(chosen("", "fr_CA"), QStringLiteral("fr"));
        QCOMPARE(chosen("", "pt_PT"), QStringLiteral("pt"));
        QCOMPARE(chosen("", "gl_ES"), QStringLiteral("es"));
        QCOMPARE(chosen("", "sv_SE"), QStringLiteral("en"));
        QCOMPARE(chosen("", "C"), QStringLiteral("en"));
        QCOMPARE(chosen("de", "es_ES"), QStringLiteral("de"));
        QCOMPARE(chosen("xx", "it_IT"), QStringLiteral("it")); // uno que ya no exista
        PreferencesDialog dialog(QStringLiteral("it"), 0);
        QCOMPARE(dialog.language(), QStringLiteral("it"));
    }

    // Un %1 perdido se nota tarde: solo cuando sale ese aviso.
    void translationsKeepTheirPlaces()
    {
        static const QRegularExpression place(QStringLiteral("%(\\d|Ln)"));
        const auto places = [](const QString &text) {
            QSet<QString> found;
            for (auto it = place.globalMatch(text); it.hasNext();)
                found.insert(it.next().captured());
            return found;
        };
        for (const InterfaceLanguage &l : interfaceLanguages()) {
            QFile ts(QStringLiteral(TRANSLATIONS_DIR "/libros_%1.ts").arg(l.code));
            QVERIFY(ts.open(QIODevice::ReadOnly));
            QXmlStreamReader xml(&ts);
            QString source;
            bool plural = false; // la traducción va en varios `numerusform`
            while (!xml.atEnd()) {
                if (xml.readNext() != QXmlStreamReader::StartElement)
                    continue;
                if (xml.name() == QLatin1String("message")) {
                    plural = xml.attributes().value(QLatin1String("numerus")) == QLatin1String("yes");
                } else if (xml.name() == QLatin1String("source")) {
                    source = xml.readElementText();
                } else if (xml.name() == QLatin1String("numerusform")
                    || (xml.name() == QLatin1String("translation") && !plural)) {
                    const QString text = xml.readElementText();
                    QVERIFY2(places(text) == places(source), qPrintable(l.code + QStringLiteral(": ") + text));
                }
            }
            QVERIFY(!xml.hasError());
        }
    }

    void everyTextIsTranslated_data()
    {
        QTest::addColumn<QString>("file");
        for (const InterfaceLanguage &l : interfaceLanguages())
            QTest::newRow(qPrintable(l.code)) << QStringLiteral("libros_%1.ts").arg(l.code);
    }

    void everyTextIsTranslated()
    {
        QFETCH(QString, file);
        QFile ts(QStringLiteral(TRANSLATIONS_DIR "/") + file);
        QVERIFY(ts.open(QIODevice::ReadOnly));
        QXmlStreamReader xml(&ts);
        int count = 0;
        QString source;
        while (!xml.atEnd()) {
            xml.readNext();
            if (!xml.isStartElement())
                continue;
            if (xml.name() == QLatin1String("source"))
                source = xml.readElementText();
            if (xml.name() == QLatin1String("translation")) {
                ++count;
                QVERIFY2(!xml.attributes().hasAttribute(QLatin1String("type")), qPrintable(source));
            }
        }
        QVERIFY(!xml.hasError());
        QVERIFY(count >= 5);
    }

    // Una búsqueda guardada de algo de lo que ya no hay libros no enseña ninguno: enseñarlos todos sería engañar.
    void savedSearchesOfWhatIsGone_data()
    {
        QTest::addColumn<QString>("what");
        for (const char *what : { "idioma", "formato", "carpeta", "etiqueta" })
            QTest::newRow(what) << QString::fromLatin1(what);
    }

    void savedSearchesOfWhatIsGone()
    {
        QFETCH(QString, what);
        Fixture f;
        f.threeBooks();
        f.write(QStringLiteral("libros/Oeste/Gil, Ana - Notas.txt"), "hola");
        f.startWithBooks(4);
        QTRY_VERIFY_WITH_TIMEOUT(f.titles().contains(QStringLiteral("Notas")), 15000);
        const qint64 work = f.window->model()->workId(int(f.titles().indexOf(QStringLiteral("Notas"))));
        FilterPanel *filters = f.window->filters();
        QTreeWidget *tree = filters->tree();
        QComboBox *box = what == QLatin1String("idioma") ? filters->languageBox()
            : what == QLatin1String("formato")           ? filters->formatBox()
                                                         : filters->tagBox();
        const QString text = what == QLatin1String("etiqueta") ? QStringLiteral("Mar") : QString();
        const auto at = [&] {
            return what == QLatin1String("etiqueta") ? box->findText(text)
                                                     : box->findData(what == QLatin1String("idioma") ? QStringLiteral("pt") : QStringLiteral("txt"));
        };
        const auto folder = [&] {
            const QList<QTreeWidgetItem *> found = tree->findItems(QStringLiteral("Oeste"), Qt::MatchExactly | Qt::MatchRecursive);
            return found.isEmpty() ? nullptr : found.first();
        };
        BookEdit put, take;
        if (what == QLatin1String("idioma")) {
            put.language = QStringLiteral("pt");
            take.language = QStringLiteral("es");
        } else if (what == QLatin1String("etiqueta")) {
            put.addTags = { text };
            take.removeTags = { text };
        }
        const bool byFile = what == QLatin1String("carpeta") || what == QLatin1String("formato");
        if (!byFile)
            f.library->edit({ work }, put);
        if (what == QLatin1String("carpeta")) {
            tree->setCurrentItem(folder());
        } else {
            QTRY_VERIFY_WITH_TIMEOUT(at() > 0, 15000);
            box->setCurrentIndex(at());
        }
        TRY_TITLES(QStringLiteral("Notas"));
        f.window->askText = [](const QString &, const QString &) { return QStringLiteral("La mía"); };
        f.action(QStringLiteral("Guardar esta búsqueda…"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(filters->savedSearches().size(), 1, 15000);
        filters->clear();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 4, 15000);
        if (byFile) {
            QVERIFY(QFile::remove(f.path(QStringLiteral("libros/Oeste/Gil, Ana - Notas.txt"))));
            f.library->scanAll();
        } else {
            f.library->edit({ work }, take);
        }
        if (what == QLatin1String("carpeta"))
            QTRY_VERIFY_WITH_TIMEOUT(!folder(), 15000);
        else
            QTRY_VERIFY_WITH_TIMEOUT(at() < 0, 15000);

        const auto saved = [&] { return tree->findItems(QStringLiteral("La mía"), Qt::MatchExactly | Qt::MatchRecursive).value(0); };
        QVERIFY(saved());
        tree->setCurrentItem(saved());
        QTRY_COMPARE_WITH_TIMEOUT(f.window->model()->rowCount(), 0, 15000);
        QVERIFY(filters->hasFilter());
        QCOMPARE(f.errors, QStringList());
        // Y sigue así cuando se ponen al día los recuentos.
        const SignalRecorder facets(f.library.get(), &Library::facetsReady);
        f.library->loadFacets();
        QVERIFY(facets.wait());
        QVERIFY(filters->hasFilter());
        QCOMPARE(f.window->model()->rowCount(), 0);
        filters->clear();
        QTRY_VERIFY_WITH_TIMEOUT(f.window->model()->rowCount() >= 3, 15000);
    }

    // Filtrando por un autor que se une a otro, o que cambia de nombre, se sigue viendo lo suyo.
    void theAuthorFilterFollowsTheAuthor()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.chooseRow(0, albatros);
        QVERIFY(f.window->panel()->book());
        const NamedRef eva = f.window->panel()->book()->people.first();
        emit f.window->panel()->authorClicked(eva);
        TRY_TITLES(albatros);
        f.library->renameAuthor(eva.id, QStringLiteral("Eva María Nadal"));
        QTRY_COMPARE_WITH_TIMEOUT(f.window->filters()->author()->name, QStringLiteral("Eva María Nadal"), 15000);
        TRY_TITLES(albatros);
        const SignalRecorder authors(f.library.get(), &Library::authorsReady);
        f.library->loadAuthors();
        QVERIFY(authors.wait());
        qint64 julio = 0;
        for (const AuthorInfo &author : std::get<0>(authors.last())) {
            if (author.name == QStringLiteral("Julio Ferrán"))
                julio = author.id;
        }
        f.library->mergeAuthors(julio, { eva.id });
        QTRY_COMPARE_WITH_TIMEOUT(f.window->filters()->author()->id, julio, 15000);
        TRY_TITLES(albatros, faro, goleta);
    }

    // La «x» de borrar lo escrito está cuando hay algo escrito, también si no lo ha escrito el usuario.
    void theClearButtonFollowsTheText()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QLineEdit *box = f.window->searchBox();
        const auto shown = [&] {
            const QToolButton *button = box->findChild<QToolButton *>();
            return button && button->property("opacity").toDouble() > 0.5;
        };
        QTest::keyClicks(box, QStringLiteral("goleta"));
        TRY_TITLES(goleta);
        QTRY_VERIFY(shown());
        f.window->askText = [](const QString &, const QString &) { return QStringLiteral("Goletas"); };
        f.action(QStringLiteral("Guardar esta búsqueda…"))->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(f.window->filters()->savedSearches().size(), 1, 15000);
        f.chooseRow(0, goleta);
        QVERIFY(f.window->panel()->book());
        emit f.window->panel()->authorClicked(f.window->panel()->book()->people.first());
        TRY_TITLES(faro, goleta);
        QCOMPARE(box->text(), QString());
        QTRY_VERIFY(!shown());
        QTreeWidget *tree = f.window->filters()->tree();
        tree->setCurrentItem(tree->findItems(QStringLiteral("Goletas"), Qt::MatchExactly | Qt::MatchRecursive).value(0));
        TRY_TITLES(goleta);
        QCOMPARE(box->text(), QStringLiteral("goleta"));
        QTRY_VERIFY(shown());
    }

    // Al cambiar de idioma cambia también lo que ya estaba dicho.
    void noticesChangeLanguageToo()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        f.chooseRow(1, faro);
        f.library->edit({ f.window->chosenWork() }, [] {
            BookEdit e;
            e.title = QStringLiteral("El faro nuevo");
            return e;
        }());
        const auto said = [&] { return f.window->scanBar()->undoLabel()->text(); };
        QTRY_VERIFY_WITH_TIMEOUT(said().contains(QStringLiteral("Corregido")), 15000);
        QTranslator translator;
        QVERIFY(translator.load(QStringLiteral(QM_DIR "/libros_en.qm")));
        QApplication::installTranslator(&translator);
        QTRY_VERIFY(!said().contains(QStringLiteral("Corregido")));
        QVERIFY(said().contains(QStringLiteral("El faro nuevo")));
        QApplication::removeTranslator(&translator);
        QTRY_VERIFY(said().contains(QStringLiteral("Corregido")));
    }

    // Lo leído antes de un cambio puede llegar después: no vale.
    void rowsReadBeforeAChangeAreIgnored()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        const SearchRow old = Store::open(f.path(QStringLiteral("datos/c.sqlite")))->rows({ f.window->model()->workId(0) }).first();
        BookEdit e;
        e.title = QStringLiteral("Albatros corregido");
        bool changed = false, sent = false;
        connect(f.library.get(), &Library::changed, f.window.get(), [&] { changed = true; });
        connect(f.library.get(), &Library::searchDone, f.window.get(), [&] {
            if (changed && !std::exchange(sent, true))
                emit f.library->rowsReady({ old }, 1);
        });
        f.library->edit({ old.workId }, e);
        QTRY_VERIFY_WITH_TIMEOUT(sent, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(f.titles().contains(*e.title), 15000);
    }

    // Se pide corregir uno, y enseguida otro: se abre el último, una vez.
    void editingTwoInARow()
    {
        Fixture f;
        f.threeBooks();
        f.startWithBooks(3);
        QAction *edit = nullptr;
        for (QAction *action : f.window->findChildren<QAction *>()) {
            if (action->shortcut() == QKeySequence(Qt::Key_F2))
                edit = action;
        }
        QVERIFY(edit);
        f.select({ 0 });
        edit->trigger();
        f.select({ 1 });
        edit->trigger();
        const auto *dialog = f.dialog<EditDialog>();
        QVERIFY(dialog);
        QStringList texts;
        for (const QLineEdit *line : dialog->findChildren<QLineEdit *>())
            texts << line->text();
        QVERIFY(texts.contains(faro));
        QVERIFY(!texts.contains(albatros));
        QCOMPARE(f.window->findChildren<EditDialog *>().size(), 1);
    }
};

QTEST_MAIN(TestApp)
#include "tst_app.moc"
