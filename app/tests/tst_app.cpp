// La ventana, sin pantalla: lo que ve y hace quien la usa.

#include "AuthorsDialog.hpp"
#include "BackupsDialog.hpp"
#include "CoverDelegate.hpp"
#include "DuplicatesDialog.hpp"
#include "EditDialog.hpp"
#include "EpubBuilder.hpp"
#include "IssuesDialog.hpp"
#include "MainWindow.hpp"
#include "PreferencesDialog.hpp"
#include "Session.hpp"

#include "libros/Migrations.hpp"
#include "libros/formats/Formats.hpp"

#include <QAction>
#include <QApplication>
#include <QBuffer>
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
#include <QStyleOptionViewItem>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QWheelEvent>
#include <QXmlStreamReader>

using namespace libros;
using namespace libros::test;

namespace {

struct FakeOpener : Opener {
    QStringList opened;
    QStringList shown;
    bool works = true;
    bool open(const QString &path) override
    {
        opened << path;
        return works;
    }
    bool showInFolder(const QString &path) override
    {
        shown << path;
        return works;
    }
};

struct Fixture {
    QTemporaryDir dir;
    std::shared_ptr<ReaderRegistry> readers = std::make_shared<ReaderRegistry>();
    std::unique_ptr<covers::CoverLoader> covers;
    std::unique_ptr<Library> library;
    std::unique_ptr<Settings> settings;
    FakeOpener opener;
    std::unique_ptr<MainWindow> window;
    QStringList errors;
    QStringList questions;
    bool answer = true;
    QString folder;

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
    }

    void start()
    {
        window.reset();
        library.reset();
        covers = std::make_unique<covers::CoverLoader>(path(QStringLiteral("cache")), readers);
        library = std::make_unique<Library>(path(QStringLiteral("datos/c.sqlite")), readers);
        settings = std::make_unique<Settings>(path(QStringLiteral("ajustes.ini")));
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

} // namespace

#define TRY_TITLES(...) QTRY_COMPARE_WITH_TIMEOUT(f.titles(), (QStringList { __VA_ARGS__ }), 15000)

class TestApp : public QObject {
    Q_OBJECT

private:
    const QString faro = QStringLiteral("El faro");
    const QString goleta = QStringLiteral("La goleta");
    const QString albatros = QStringLiteral("Albatros");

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
        f.action(QStringLiteral("Cambiar de sitio la colección…"))->trigger();
        QTest::qWait(50);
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
        QCOMPARE(dialog->table()->rowCount(), 1);
        QCOMPARE(dialog->table()->item(0, 0)->text(), QStringLiteral("roto.epub"));
        QCOMPARE(dialog->table()->item(0, 2)->text(), QStringLiteral("Sur"));
        dialog->close();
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
            QTRY_VERIFY(label->width() >= label->fontMetrics().horizontalAdvance(line));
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

    void everyTextIsTranslated_data()
    {
        QTest::addColumn<QString>("file");
        QTest::newRow("en") << QStringLiteral("libros_en.ts");
        QTest::newRow("es") << QStringLiteral("libros_es.ts");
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
};

QTEST_MAIN(TestApp)
#include "tst_app.moc"
