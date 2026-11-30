// La ventana, sin pantalla: lo que ve y hace quien la usa.

#include "EpubBuilder.hpp"
#include "IssuesDialog.hpp"
#include "MainWindow.hpp"
#include "PreferencesDialog.hpp"

#include "libros/formats/Formats.hpp"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMenuBar>
#include <QTemporaryDir>
#include <QTest>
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

    void preferencesDialog()
    {
        PreferencesDialog untouched(QString(), 0);
        QCOMPARE(untouched.language(), QString());
        QCOMPARE(untouched.fontSize(), 0);
        PreferencesDialog chosen(QStringLiteral("en"), 14);
        QCOMPARE(chosen.language(), QStringLiteral("en"));
        QCOMPARE(chosen.fontSize(), 14);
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
