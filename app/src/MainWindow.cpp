#include "MainWindow.hpp"

#include "CleanupDialog.hpp"
#include "ConvertDialog.hpp"
#include "CopyDialog.hpp"
#include "CoverDelegate.hpp"
#include "DuplicatesDialog.hpp"
#include "EditDialog.hpp"
#include "BackupsDialog.hpp"
#include "IssuesDialog.hpp"
#include "PlainText.hpp"
#include "PreferencesDialog.hpp"
#include "SelectedRows.hpp"
#include "VerticalScrollArea.hpp"
#include "WheelZoom.hpp"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QFileDialog>
#include <QStandardPaths>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPixmap>
#include <QPointer>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QScreen>
#include <QScrollBar>
#include <QSlider>
#include <QSplitter>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace libros {

namespace {

constexpr qsizetype manyToEdit = 500;
constexpr qsizetype manyToGroup = 10;
// Por encima, rehacer la selección costaría más de lo que vale.
constexpr qsizetype maxRanges = 5000;

// Escribir en la lista no busca en ella: para eso está la casilla, y recorrerla pediría los datos de todos.
template<typename View>
class BookList : public View {
public:
    using View::View;
    void keyboardSearch(const QString &) override { }
};

constexpr int coverStep = 10; // de cada paso de la rueda o del teclado, en tanto por ciento

// Al cambiar de tamaño las portadas, lo que se estaba mirando sigue a la vista, y a la misma altura:
// el libro elegido, si se ve, y si no el primero de los que se ven.
class Place {
public:
    explicit Place(QListView *list)
        : Place(list, list->viewport()->size())
    {
    }

    // Con el tamaño que tenía, si está cambiando.
    Place(QListView *list, const QSize &size)
        : list_(list)
    {
        if (!list->isVisible())
            return;
        const QRect view(QPoint(0, 0), size);
        index_ = list->currentIndex();
        if (!index_.isValid() || !view.intersects(list->visualRect(index_)))
            index_ = list->indexAt(QPoint(list->gridSize().width() / 2, list->gridSize().height() / 2));
        if (index_.isValid())
            top_ = list->visualRect(index_).top();
    }

    void restore() const
    {
        if (!index_.isValid())
            return;
        list_->doItemsLayout(); // ya: hasta entonces no se sabe dónde cae cada libro
        QScrollBar *bar = list_->verticalScrollBar();
        bar->setValue(bar->value() + list_->visualRect(index_).top() - top_);
        // La ventana puede haberse quedado sin sitio para él entero.
        if (!list_->viewport()->rect().contains(list_->visualRect(index_)))
            list_->scrollTo(index_, QAbstractItemView::EnsureVisible);
    }

private:
    QListView *list_;
    QPersistentModelIndex index_;
    int top_ = 0;
};

} // namespace

MainWindow::MainWindow(
    Library &library, covers::CoverLoader &covers, Settings &settings, Opener &opener, QWidget *parent)
    : QMainWindow(parent)
    , library_(library)
    , covers_(covers)
    , settings_(settings)
    , opener_(opener)
{
    // Una sola vez: al recuperar una copia se crea otra ventana, y la letra ya es la elegida.
    static const double systemFont = QApplication::font().pointSizeF();
    systemFont_ = systemFont;
    askFolder = [this] {
        return QFileDialog::getExistingDirectory(this, tr("¿En qué carpeta están los libros?"));
    };
    askConfirmation = [this](const QString &text, const QString &button) {
        QMessageBox box(QMessageBox::Question, windowTitle(), QString(), QMessageBox::NoButton, this);
        box.setTextFormat(Qt::PlainText);
        box.setText(text);
        QAbstractButton *yes = box.addButton(button, QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(tr("Cancelar"), QMessageBox::RejectRole));
        box.exec();
        return box.clickedButton() == yes;
    };
    askSaveFile = [this] {
        QFileDialog dialog(this, tr("Exportar esta lista"), QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        const QString csv = tr("Hoja de cálculo (*.csv)"), json = tr("JSON (*.json)");
        dialog.setNameFilters({ csv, json });
        dialog.setDefaultSuffix(QStringLiteral("csv"));
        connect(&dialog, &QFileDialog::filterSelected, &dialog, [&dialog, json](const QString &filter) {
            dialog.setDefaultSuffix(filter == json ? QStringLiteral("json") : QStringLiteral("csv"));
        });
        return dialog.exec() == QDialog::Accepted ? dialog.selectedFiles().value(0) : QString();
    };
    showError = [this](const QString &text) {
        QMessageBox box(QMessageBox::Information, windowTitle(), QString(), QMessageBox::NoButton, this);
        box.setTextFormat(Qt::PlainText);
        box.setText(text);
        box.addButton(tr("Aceptar"), QMessageBox::AcceptRole);
        box.exec();
    };

    askText = [this](const QString &text, const QString &value) {
        QInputDialog dialog(this);
        dialog.setWindowTitle(windowTitle());
        dialog.setLabelText(text);
        dialog.setTextValue(value);
        dialog.setOkButtonText(tr("Aceptar"));
        dialog.setCancelButtonText(tr("Cancelar"));
        return dialog.exec() == QDialog::Accepted ? dialog.textValue().simplified() : QString();
    };

    model_ = new BookModel(library_, covers_, this);
    pages_ = new QStackedWidget(this);
    welcome_ = buildWelcome();
    libraryPage_ = buildLibrary();
    auto *blank = new QWidget(this); // mientras se abre el catálogo
    pages_->addWidget(blank);
    pages_->addWidget(welcome_);
    pages_->addWidget(libraryPage_);
    setCentralWidget(pages_);

    bar_ = new ScanBar(this);
    statusBar()->setSizeGripEnabled(false);
    statusBar()->addWidget(bar_, 1);
    buildMenus();
    showPage(blank);
    connectLibrary();

    // Se busca mientras se escribe; una pausa mínima evita buscar a cada letra de una palabra
    // tecleada deprisa.
    searchTimer_.setSingleShot(true);
    searchTimer_.setInterval(40);
    connect(&searchTimer_, &QTimer::timeout, this, &MainWindow::search);
    refreshTimer_.setSingleShot(true);
    refreshTimer_.setInterval(1500);
    connect(&refreshTimer_, &QTimer::timeout, this, &MainWindow::refresh);

    // La ficha del libro llega enseguida; si tarda, que no parezca que es la del elegido.
    waitTimer_.setSingleShot(true);
    waitTimer_.setInterval(250);
    connect(&waitTimer_, &QTimer::timeout, this, [this] {
        if (!isPanelCurrent())
            panel_->setWaiting();
    });

    // La primera vez, según la pantalla; después, como la deje quien lo usa.
    const QSize available = QGuiApplication::primaryScreen()->availableSize();
    resize(std::clamp(available.width() * 6 / 10, std::min(1180, available.width()), 1800),
        std::clamp(available.height() * 8 / 10, std::min(760, available.height()), 1300));
    if (!settings_.geometry().isEmpty())
        restoreGeometry(settings_.geometry());
    if (!settings_.splitter().isEmpty())
        splitter_->restoreState(settings_.splitter());
    splitter_->setChildrenCollapsible(false);
    setCoverView(settings_.coverView());
    {
        // Sin buscar todavía: el catálogo no está abierto.
        const QSignalBlocker blocker(order_);
        order_->setCurrentIndex(std::clamp(settings_.sortOrder(), 0, order_->count() - 1));
    }
    applyFont();
    retranslate();
    // Los paneles de los lados, según la letra (ya aplicada): si no, los nombres de las carpetas
    // se cortan. La próxima vez, como los deje quien lo usa.
    const QList<int> sizes = splitter_->sizes();
    if (settings_.splitter().isEmpty() || sizes.contains(0)) { // plegados, no se sabría cómo volver a verlos
        const int unit = QFontMetrics(QApplication::font()).averageCharWidth();
        // Sin dejar a la lista en nada con la letra muy grande.
        const int most = width() * 3 / 10;
        splitter_->setSizes({ std::min(std::max(230, unit * 34), most), 700, std::min(std::max(290, unit * 40), most) });
    }
}

QWidget *MainWindow::buildWelcome()
{
    auto *page = new QWidget(this);
    welcomeText_ = new QLabel(page);
    welcomeText_->setAlignment(Qt::AlignCenter);
    welcomeText_->setWordWrap(true);
    welcomeButton_ = new QPushButton(page);
    welcomeButton_->setDefault(true);
    welcomeButton_->setAutoDefault(true);
    welcomeButton_->setMinimumHeight(welcomeButton_->fontMetrics().height() * 3);
    welcomeButton_->setMinimumWidth(welcomeButton_->fontMetrics().averageCharWidth() * 36);
    welcomeNote_ = new QLabel(page);
    welcomeNote_->setAlignment(Qt::AlignCenter);
    welcomeNote_->setWordWrap(true);
    auto *layout = new QVBoxLayout(page);
    layout->addStretch(2);
    layout->addWidget(welcomeText_);
    layout->addSpacing(16);
    layout->addWidget(welcomeButton_, 0, Qt::AlignCenter);
    layout->addSpacing(16);
    layout->addWidget(welcomeNote_);
    layout->addStretch(3);
    connect(welcomeButton_, &QPushButton::clicked, this, &MainWindow::addFolder);
    return page;
}

QWidget *MainWindow::buildLibrary()
{
    auto *page = new QWidget(this);
    search_ = new QLineEdit(page);
    search_->setClearButtonEnabled(true);
    search_->installEventFilter(this);
    orderLabel_ = new QLabel(page);
    order_ = new QComboBox(page);
    for (const SortOrder order :
        { SortOrder::Title, SortOrder::Author, SortOrder::Series, SortOrder::Published, SortOrder::Added })
        order_->addItem(QString(), int(order));
    orderLabel_->setBuddy(order_);
    coversButton_ = new QToolButton(page);
    tableButton_ = new QToolButton(page);
    for (QToolButton *button : { coversButton_, tableButton_ })
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);

    auto *top = new QHBoxLayout;
    top->addWidget(search_, 1);
    top->addWidget(orderLabel_);
    top->addWidget(order_);
    top->addWidget(coversButton_);
    top->addWidget(tableButton_);
    coverSlider_ = new QSlider(Qt::Horizontal, page);
    coverSlider_->setRange(Settings::minimumCoverZoom, Settings::maximumCoverZoom);
    coverSlider_->setSingleStep(coverStep);
    coverSlider_->setPageStep(coverStep * 2);
    coverSlider_->setValue(settings_.coverZoom());
    coverSlider_->setFixedWidth(110);
    top->addWidget(coverSlider_);

    filters_ = new FilterPanel(page);

    list_ = new BookList<QListView>(page);
    list_->setModel(model_);
    delegate_ = new CoverDelegate(list_);
    list_->setItemDelegate(delegate_);
    list_->setViewMode(QListView::IconMode);
    list_->setResizeMode(QListView::Adjust);
    list_->setMovement(QListView::Static);
    list_->setUniformItemSizes(true);
    list_->setDragEnabled(false); // aquí no se mueve ningún fichero
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setMouseTracking(true);
    list_->viewport()->installEventFilter(this);
    // Por filas, como la tabla, con la que comparte la selección.
    list_->setSelectionBehavior(QAbstractItemView::SelectRows);
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);

    table_ = new BookList<QTableView>(page);
    table_->setModel(model_);
    table_->setSelectionModel(list_->selectionModel());
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_->setShowGrid(false);
    table_->setAlternatingRowColors(true);
    table_->setWordWrap(false);
    table_->setTabKeyNavigation(false);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table_->horizontalHeader()->setHighlightSections(false);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table_->horizontalHeader()->resizeSection(BookModel::TitleColumn, 260);
    table_->horizontalHeader()->resizeSection(BookModel::AuthorColumn, 160);
    table_->horizontalHeader()->resizeSection(BookModel::SeriesColumn, 110);
    table_->horizontalHeader()->resizeSection(BookModel::FormatColumn, 70);

    emptyPage_ = new QWidget(page);
    emptyText_ = new QLabel(emptyPage_);
    emptyText_->setAlignment(Qt::AlignCenter);
    emptyText_->setWordWrap(true);
    emptyText_->setTextFormat(Qt::PlainText);
    emptyButton_ = new QPushButton(emptyPage_);
    auto *emptyLayout = new QVBoxLayout(emptyPage_);
    emptyLayout->addStretch(2);
    emptyLayout->addWidget(emptyText_);
    emptyLayout->addWidget(emptyButton_, 0, Qt::AlignCenter);
    emptyLayout->addStretch(3);

    views_ = new QStackedWidget(page);
    views_->addWidget(list_);
    views_->addWidget(table_);
    views_->addWidget(emptyPage_);

    panel_ = new BookPanel(covers_, page);

    splitter_ = new QSplitter(Qt::Horizontal, page);
    // Con la letra grande o en una pantalla baja no cabe todo: se puede bajar.
    auto *filterArea = new VerticalScrollArea(page);
    filterArea->setWidget(filters_);
    splitter_->addWidget(filterArea);
    splitter_->addWidget(views_);
    splitter_->addWidget(panel_);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setStretchFactor(2, 0);

    auto *layout = new QVBoxLayout(page);
    layout->addLayout(top);
    layout->addWidget(splitter_, 1);

    connect(search_, &QLineEdit::textChanged, this, [this] {
        if (!settingText_)
            searchTimer_.start();
    });
    connect(order_, &QComboBox::currentIndexChanged, this, [this] {
        settings_.setSortOrder(order_->currentIndex());
        search();
    });
    connect(filters_, &FilterPanel::filterChanged, this, &MainWindow::search);
    connect(filters_, &FilterPanel::addFolderRequested, this, &MainWindow::addFolder);
    connect(filters_, &FilterPanel::collectionMenuRequested, this, &MainWindow::showCollectionMenu);
    connect(coversButton_, &QToolButton::clicked, this, [this] { setCoverView(true); });
    connect(tableButton_, &QToolButton::clicked, this, [this] { setCoverView(false); });
    connect(coverSlider_, &QSlider::valueChanged, this, &MainWindow::setCoverZoom);
    new WheelZoom(this, [this](QWidget *under, int steps) { zoomWheel(under, steps); });
    connect(list_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (!restoring_)
            ++selectionStamp_;
        onCurrentChanged();
    });
    connect(list_, &QWidget::customContextMenuRequested, this,
        [this](const QPoint &at) { showBookMenu(list_->viewport()->mapToGlobal(at)); });
    connect(table_, &QWidget::customContextMenuRequested, this,
        [this](const QPoint &at) { showBookMenu(table_->viewport()->mapToGlobal(at)); });
    connect(filters_, &FilterPanel::savedSearchChosen, this, &MainWindow::applySavedSearch);
    connect(filters_, &FilterPanel::savedSearchMenuRequested, this,
        [this](const SavedSearch &search, const QPoint &at) {
            QMenu menu(this);
            menu.addAction(tr("Olvidar esta búsqueda"), this, [this, id = search.id] { library_.deleteSearch(id); });
            menu.exec(at);
        });
    connect(list_, &QListView::doubleClicked, this, &MainWindow::openCurrent);
    connect(table_, &QTableView::doubleClicked, this, &MainWindow::openCurrent);
    for (QAbstractItemView *view : { static_cast<QAbstractItemView *>(list_), static_cast<QAbstractItemView *>(table_) })
        view->installEventFilter(this);
    // Pulsar en una cabecera ordena por esa columna, si por ella se puede ordenar.
    table_->horizontalHeader()->setSectionsClickable(true);
    connect(table_->horizontalHeader(), &QHeaderView::sectionClicked, this, [this](int section) {
        if (section <= BookModel::SeriesColumn)
            order_->setCurrentIndex(section);
    });
    connect(emptyButton_, &QPushButton::clicked, this, [this] {
        search_->clear();
        filters_->clear();
    });
    connect(panel_, &BookPanel::openRequested, this, [this](qint64 file, OpenMode mode) {
        if (file)
            library_.prepareOpen(file, mode);
    });
    connect(panel_, &BookPanel::copyRequested, this, [this] {
        if (isPanelCurrent())
            copySelected();
    });
    connect(panel_, &BookPanel::editRequested, this, [this] {
        if (isPanelCurrent())
            editSelected();
    });
    connect(panel_, &BookPanel::groupRequested, this, [this] {
        if (isPanelCurrent())
            groupSelected();
    });
    connect(panel_, &BookPanel::confirmRequested, this, [this] {
        if (isPanelCurrent())
            confirmSelected();
    });
    connect(panel_, &BookPanel::resetRequested, this, [this] {
        if (isPanelCurrent())
            resetSelected();
    });
    connect(panel_, &BookPanel::splitRequested, this, [this] {
        if (isPanelCurrent())
            splitCurrent();
    });
    // Los repetidos de un libro, sacados de los de todos: así dicen por qué, y no están los que ya se ha dicho
    // que no lo son.
    connect(panel_, &BookPanel::duplicatesRequested, this, [this](const QList<qint64> &ids) {
        DuplicateGroup group;
        group.workIds = ids.mid(0, 2);
        group.title = panel_->titleText();
        group.reason = panel_->book() && !panel_->book()->isbn.isEmpty() ? DuplicateReason::SameIsbn : DuplicateReason::SameTitle;
        group.safe = false;
        duplicatesOf_ = group;
        duplicatesFor_ = ids.value(0);
        library_.loadDuplicates();
    });
    // Ver lo demás de un autor o de una serie es empezar otra búsqueda.
    connect(panel_, &BookPanel::authorClicked, this, [this](const NamedRef &ref) {
        setSearchText({});
        filters_->filterByAuthor(ref);
    });
    connect(panel_, &BookPanel::seriesClicked, this, [this](const NamedRef &ref) {
        setSearchText({});
        filters_->filterBySeries(ref);
    });
    connect(panel_, &BookPanel::tagClicked, this, [this](const NamedRef &ref) {
        setSearchText({});
        filters_->filterByTag(ref);
    });
    return page;
}

void MainWindow::buildMenus()
{
    collectionsMenu_ = menuBar()->addMenu(QString());
    addAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::addFolder);
    updateAction_ = collectionsMenu_->addAction(QString(), this, [this] { library_.scanAll(); });
    updateAction_->setShortcut(QKeySequence(Qt::Key_F5));
    collectionsMenu_->addSeparator();
    copyAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::copySelected);
    copyAction_->setShortcut(QKeySequence(Qt::Key_F7));
    convertAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::convertSelected);
    convertAction_->setShortcut(QKeySequence(Qt::Key_F8));
    collectionsMenu_->addSeparator();
    moveAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::moveSelectedCollection);
    removeAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::removeSelectedCollection);
    collectionsMenu_->addSeparator();
    exportAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::exportList);
    backupsAction_ = collectionsMenu_->addAction(QString(), this, [this] { library_.loadBackups(); });
    collectionsMenu_->addSeparator();
    preferencesAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::showPreferences);
    quitAction_ = collectionsMenu_->addAction(QString(), this, &QWidget::close);
    quitAction_->setShortcut(QKeySequence::Quit);
    connect(collectionsMenu_, &QMenu::aboutToShow, this, [this] {
        const bool one = filters_->selectedCollection().has_value();
        moveAction_->setEnabled(one);
        removeAction_->setEnabled(one);
        exportAction_->setEnabled(!model_->works().isEmpty());
        updateActions();
    });

    editMenu_ = menuBar()->addMenu(QString());
    undoAction_ = editMenu_->addAction(QString(), this, &MainWindow::undo);
    undoAction_->setAutoRepeat(false); // mantener la tecla no es deshacerlo todo
    undoAction_->setShortcut(QKeySequence::Undo); // mientras se escribe en una casilla, es de la casilla
    undoAction_->setEnabled(false);
    redoAction_ = editMenu_->addAction(QString(), this, &MainWindow::redo);
    redoAction_->setAutoRepeat(false);
    redoAction_->setShortcuts(QKeySequence::Redo); // los del sistema, que son los que entienden las casillas
    redoAction_->setEnabled(false);
    editMenu_->addSeparator();
    editAction_ = editMenu_->addAction(QString(), this, &MainWindow::editSelected);
    editAction_->setShortcut(QKeySequence(Qt::Key_F2));
    confirmAction_ = editMenu_->addAction(QString(), this, &MainWindow::confirmSelected);
    resetAction_ = editMenu_->addAction(QString(), this, &MainWindow::resetSelected);
    editMenu_->addSeparator();
    groupAction_ = editMenu_->addAction(QString(), this, &MainWindow::groupSelected);
    groupAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_G));
    splitAction_ = editMenu_->addAction(QString(), this, &MainWindow::splitCurrent);
    editMenu_->addSeparator();
    duplicatesAction_ = editMenu_->addAction(QString(), this, [this] {
        duplicatesWanted_ = true;
        library_.loadDuplicates();
    });
    cleanupAction_ = editMenu_->addAction(QString(), this, [this] {
        cleanupWanted_ = true;
        library_.loadRepeated();
    });
    authorsAction_ = editMenu_->addAction(QString(), this, &MainWindow::showAuthors);
    editMenu_->addSeparator();
    saveSearchAction_ = editMenu_->addAction(QString(), this, &MainWindow::saveCurrentSearch);
    forgetMenu_ = editMenu_->addMenu(QString());
    connect(forgetMenu_, &QMenu::aboutToShow, this, &MainWindow::fillForgetMenu);
    connect(editMenu_, &QMenu::aboutToShow, this, &MainWindow::updateActions);
    viewMenu_ = menuBar()->addMenu(QString());
    coversAction_ = viewMenu_->addAction(QString(), this, [this] { setCoverView(true); });
    coversAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_1));
    tableAction_ = viewMenu_->addAction(QString(), this, [this] { setCoverView(false); });
    tableAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_2));
    auto *group = new QActionGroup(this);
    for (QAction *action : { coversAction_, tableAction_ }) {
        action->setCheckable(true);
        group->addAction(action);
    }
    coversButton_->setDefaultAction(coversAction_);
    tableButton_->setDefaultAction(tableAction_);
    viewMenu_->addSeparator();
    reviewMenu_ = viewMenu_->addMenu(QString());
    connect(reviewMenu_, &QMenu::aboutToShow, this, &MainWindow::fillReviewMenu);
    viewMenu_->addSeparator();
    biggerAction_ = viewMenu_->addAction(QString(), this, [this] { changeFont(+1); });
    biggerAction_->setShortcuts({ QKeySequence(Qt::CTRL | Qt::Key_Plus), QKeySequence(Qt::CTRL | Qt::Key_Equal) });
    smallerAction_ = viewMenu_->addAction(QString(), this, [this] { changeFont(-1); });
    smallerAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus));
    normalAction_ = viewMenu_->addAction(QString(), this, &MainWindow::resetFont);
    normalAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_0));
    viewMenu_->addSeparator();
    biggerCoversAction_ = viewMenu_->addAction(
        QString(), this, [this] { coverSlider_->setValue(coverSlider_->value() + coverStep); });
    biggerCoversAction_->setShortcuts({ QKeySequence(Qt::ALT | Qt::Key_Plus), QKeySequence(Qt::ALT | Qt::Key_Equal) });
    smallerCoversAction_ = viewMenu_->addAction(
        QString(), this, [this] { coverSlider_->setValue(coverSlider_->value() - coverStep); });
    smallerCoversAction_->setShortcut(QKeySequence(Qt::ALT | Qt::Key_Minus));
    // Sin atajo: Alt y el 0 del teclado numérico es como se escriben letras por su código en Windows.
    normalCoversAction_ = viewMenu_->addAction(QString(), this, [this] { coverSlider_->setValue(100); });

    helpMenu_ = menuBar()->addMenu(QString());
    aboutAction_ = helpMenu_->addAction(QString(), this, &MainWindow::showAbout);

    auto *find = new QAction(this);
    find->setShortcut(QKeySequence::Find);
    connect(find, &QAction::triggered, this, [this] {
        search_->setFocus();
        search_->selectAll();
    });
    addAction(find);
    updateActions();
}

void MainWindow::connectLibrary()
{
    connect(&library_, &Library::opened, this, [this](bool hasCollections) {
        if (!hasCollections) {
            showPage(welcome_);
            welcomeButton_->setFocus();
            return;
        }
        showPage(libraryPage_);
        search_->setFocus();
        search();
        library_.loadFacets();
        library_.loadHistory();
        library_.loadSavedSearches();
        library_.loadDuplicates();
        library_.scanAll();
    });
    connect(&library_, &Library::openFailed, this, [this](const QString &message, bool damaged) {
        // Si está estropeado y hay una copia de seguridad, es el momento de usarla. Si es otra cosa (lo
        // tiene otro programa, no hay sitio, es de una versión más moderna), sería cambiar uno bueno por
        // uno viejo.
        const QList<Backup> backups = Backups(library_.catalogPath()).list();
        const auto copy = std::find_if(backups.cbegin(), backups.cend(), [](const Backup &b) { return !b.aside; });
        if (!damaged || copy == backups.cend() || !requestRestore)
            showError(message);
        else if (confirmRestore(message, *copy))
            return;
        close();
    });
    connect(&library_, &Library::backupsReady, this, &MainWindow::showBackups);
    connect(&library_, &Library::exported, this, [this](int books, const QString &path) {
        showNotice(tr("Se han exportado %Ln libro(s) a «%1».", nullptr, books).arg(QFileInfo(path).fileName()));
    });
    connect(&library_, &Library::problem, this, &MainWindow::report);
    connect(&library_, &Library::collectionsChanged, this, [this] {
        if (pages_->currentWidget() != libraryPage_) {
            showPage(libraryPage_);
            search_->setFocus();
        }
        refresh();
    });
    connect(&library_, &Library::searchDone, this, &MainWindow::onResults);
    connect(&library_, &Library::bookReady, this, [this](const BookView &book) {
        if (book.workId == chosenWork())
            panel_->showBook(book);
    });
    connect(&library_, &Library::bookGone, this, [this](qint64 id) {
        if (id == chosenWork() || id == panel_->workId())
            panel_->clear();
    });
    connect(&library_, &Library::facetsReady, this, [this](const Facets &facets) {
        issues_ = facets.issues;
        bar_->setIssues(issues_);
        formats_.clear();
        for (const Facet &format : facets.formats)
            formats_ << format.name;
        // Si se ha quitado la última colección, se vuelve al principio.
        if (facets.collections.isEmpty() && !library_.isScanning()) {
            showPage(welcome_);
        }
        const QJsonObject before = filters_->toJson();
        filters_->setFacets(facets);
        // Lo que se estaba filtrando puede haber dejado de existir: una colección, una etiqueta, un idioma.
        if (before != filters_->toJson())
            search();
    });
    connect(&library_, &Library::issuesReady, this, [this](const QList<Issue> &issues) {
        if (issuesWanted_)
            showIssues(issues);
        issuesWanted_ = false;
    });
    connect(&library_, &Library::fileReady, this, [this](const QString &path, const QString &format, OpenMode mode) {
        if (mode == OpenMode::Read && !opener_.open(path, format, settings_.viewer(format)))
            report(tr("No hay ningún programa instalado que abra este tipo de libro."));
        else if (mode == OpenMode::ShowInFolder && !opener_.showInFolder(path))
            report(tr("No se ha podido abrir la carpeta del libro."));
    });

    connect(&library_, &Library::changed, this, &MainWindow::onChanged);
    connect(&library_, &Library::authorFollowed, filters_, &FilterPanel::followAuthor);
    connect(&library_, &Library::nothingChanged, this, [this] { showNotice({}); });
    connect(&library_, &Library::searchPrepared, this, [this](const QJsonObject &saved, const QString &missing) {
        if (missing.isEmpty()) {
            {
                const QSignalBlocker blockOrder(order_);
                setSearchText(saved.value(QStringLiteral("texto")).toString());
                order_->setCurrentIndex(std::clamp(saved.value(QStringLiteral("orden")).toInt(), 0, order_->count() - 1));
            }
            filters_->fromJson(saved);
            return;
        }
        // Quitarlo del filtro sería enseñar otra cosa como si fuera lo guardado.
        filters_->clear();
        report(tr("Esa búsqueda guardada es de «%1», que ya no está.").arg(missing));
    });
    connect(&library_, &Library::historyReady, this, [this](bool has, const Change &change) {
        undoable_ = has ? std::optional(change) : std::nullopt;
        undoAction_->setEnabled(has);
        undoAction_->setText(has ? tr("&Deshacer: %1").arg(withoutMnemonic(describe(change, false))) : tr("&Deshacer"));
    });
    connect(&library_, &Library::undoneReady, this, [this](bool has, const Change &change) {
        redoable_ = has ? std::optional(change) : std::nullopt;
        redoAction_->setEnabled(has);
        redoAction_->setText(has ? tr("Re&hacer: %1").arg(withoutMnemonic(describe(change, false))) : tr("Re&hacer"));
        // Ni deshacer ni rehacer: lo que dijera la barra ya no es verdad.
        if (!undoable_ && !redoable_)
            showNotice({});
    });
    connect(&library_, &Library::booksReady, this, [this](const QList<BookView> &books) {
        // Si mientras tanto se han pedido otros, estos ya no son.
        const bool wanted = !books.isEmpty()
            && std::all_of(books.cbegin(), books.cend(), [this](const BookView &b) { return editWanted_.contains(b.workId); });
        if (wanted) {
            editWanted_.clear();
            showEditor(books);
        }
    });
    connect(&library_, &Library::devicesReady, this, [this](const QList<Device> &devices) {
        // Se olvida antes de enseñar nada: un diálogo abierto deja pasar otras respuestas.
        const QList<qint64> ids = std::exchange(copyWanted_, {});
        if (!ids.isEmpty())
            showCopy(devices, ids);
    });
    connect(&library_, &Library::duplicatesReady, this, [this](const QList<DuplicateGroup> &groups) {
        bar_->setDuplicates(int(groups.size()));
        if (duplicatesFor_) {
            QList<DuplicateGroup> ofBook;
            for (const DuplicateGroup &group : groups) {
                if (group.workIds.contains(duplicatesFor_))
                    ofBook << group;
            }
            if (ofBook.isEmpty() && duplicatesOf_ && duplicatesOf_->workIds.size() > 1)
                ofBook << *duplicatesOf_;
            duplicatesFor_ = 0;
            duplicatesOf_.reset();
            showDuplicates(ofBook);
        }
        if (duplicatesWanted_)
            showDuplicates(groups);
        duplicatesWanted_ = false;
    });
    connect(&library_, &Library::repeatedReady, this, [this](const QList<RepeatedBook> &books) {
        if (std::exchange(cleanupWanted_, false))
            showCleanup(books);
    });
    connect(&library_, &Library::authorsReady, this,
        [this](const QList<AuthorInfo> &authors, const QList<QList<qint64>> &similar) {
            if (authors_)
                authors_->setAuthors(authors, similar);
        });
    connect(&library_, &Library::savedSearchesReady, this,
        [this](const QList<SavedSearch> &searches) { filters_->setSavedSearches(searches); });
    connect(bar_, &ScanBar::undoRequested, this, &MainWindow::undo);
    connect(bar_, &ScanBar::redoRequested, this, &MainWindow::redo);
    connect(bar_, &ScanBar::duplicatesRequested, this, [this] { duplicatesAction_->trigger(); });

    connect(&library_, &Library::scanStarted, bar_, &ScanBar::start);
    connect(&library_, &Library::scanProgress, this, [this](const QString &name, const ScanProgress &p) {
        bar_->progress(name, p);
        // Los libros van apareciendo según se encuentran (E-7).
        if (p.stage == ScanProgress::Stage::Reading && !refreshTimer_.isActive())
            refreshTimer_.start();
    });
    connect(&library_, &Library::scanDone, this, [this](const QString &name, const ScanSummary &summary) {
        bar_->done(name, summary);
        // Si no ha cambiado nada, no hay nada que volver a pintar.
        if (summary.added || summary.updated || summary.moved || summary.missing || !summary.available)
            refreshPending_ = true;
    });
    connect(&library_, &Library::scanIdle, this, [this] {
        refreshTimer_.stop();
        bar_->finish(issues_);
        if (refreshPending_) {
            refresh();
            library_.loadDuplicates();
        } else {
            library_.loadFacets();
        }
        refreshPending_ = false;
    });
    connect(bar_, &ScanBar::stopRequested, this, [this] { library_.cancelScan(); });
    connect(bar_, &ScanBar::issuesRequested, this, [this] {
        issuesWanted_ = true;
        library_.loadIssues();
    });
}

void MainWindow::start() { library_.open(); }

bool MainWindow::isWelcomeShown() const { return pages_->currentWidget() == welcome_; }

bool MainWindow::isEmptyResultShown() const
{
    return pages_->currentWidget() == libraryPage_ && views_->currentWidget() == emptyPage_;
}

qint64 MainWindow::currentWork() const
{
    const QModelIndex current = list_->currentIndex();
    return current.isValid() ? model_->workId(current.row()) : 0;
}

qint64 MainWindow::chosenWork() const
{
    const QList<int> rows = selectedRowsOf(list_->selectionModel());
    return rows.size() == 1 ? model_->workId(rows.first()) : 0;
}

// --- Textos y letra ----------------------------------------------------------------------

void MainWindow::retranslate()
{
    setWindowTitle(tr("Libros"));
    welcomeText_->setText(QStringLiteral("<h2>%1</h2><p>%2</p>")
            .arg(tr("Tus libros, en un solo sitio").toHtmlEscaped(),
                tr("Elige la carpeta donde están y podrás buscarlos todos a la vez.").toHtmlEscaped()));
    welcomeButton_->setText(tr("Añadir carpeta de libros"));
    welcomeNote_->setText(tr("El programa no cambia tus libros, ni quita ninguno si no se lo pides."));
    search_->setPlaceholderText(tr("Buscar por título, autor, serie…"));
    search_->setAccessibleName(tr("Buscar"));
    orderLabel_->setText(tr("&Ordenar por"));
    const QStringList orders { tr("Título"), tr("Autor"), tr("Serie"), tr("Fecha de publicación"),
        tr("Últimos añadidos") };
    for (int i = 0; i < orders.size(); ++i)
        order_->setItemText(i, orders[i]);
    list_->setAccessibleName(tr("Libros"));
    table_->setAccessibleName(tr("Libros"));
    emptyButton_->setText(tr("Ver todos los libros"));
    emptyText_->setText(tr("No hay ningún libro que coincida con lo que buscas."));

    collectionsMenu_->setTitle(tr("&Libros"));
    addAction_->setText(tr("&Añadir carpeta…"));
    updateAction_->setText(tr("Act&ualizar"));
    copyAction_->setText(tr("Copiar al e&Reader…"));
    convertAction_->setText(tr("Con&vertir a EPUB…"));
    moveAction_->setText(tr("&Cambiar de sitio la colección…"));
    removeAction_->setText(tr("&Quitar la colección…"));
    exportAction_->setText(tr("&Exportar esta lista…"));
    backupsAction_->setText(tr("C&opias de seguridad…"));
    preferencesAction_->setText(tr("&Preferencias…"));
    quitAction_->setText(tr("&Salir"));
    editMenu_->setTitle(tr("&Editar"));
    undoAction_->setText(undoable_ ? tr("&Deshacer: %1").arg(withoutMnemonic(describe(*undoable_, false))) : tr("&Deshacer"));
    redoAction_->setText(redoable_ ? tr("Re&hacer: %1").arg(withoutMnemonic(describe(*redoable_, false))) : tr("Re&hacer"));
    editAction_->setText(tr("&Corregir los datos…"));
    confirmAction_->setText(tr("Dar por &buenos los datos"));
    resetAction_->setText(tr("&Volver a los datos del fichero"));
    groupAction_->setText(tr("&Agrupar: son el mismo libro"));
    splitAction_->setText(tr("&Separar: no son el mismo libro"));
    duplicatesAction_->setText(tr("Libros &repetidos…"));
    cleanupAction_->setText(tr("&Quitar ficheros repetidos…"));
    authorsAction_->setText(tr("A&utores…"));
    saveSearchAction_->setText(tr("&Guardar esta búsqueda…"));
    forgetMenu_->setTitle(tr("&Olvidar una búsqueda guardada"));
    viewMenu_->setTitle(tr("&Ver"));
    coversAction_->setText(tr("&Portadas"));
    tableAction_->setText(tr("&Lista"));
    reviewMenu_->setTitle(tr("&Revisar los libros"));
    biggerAction_->setText(tr("Letra más &grande"));
    smallerAction_->setText(tr("Letra más pe&queña"));
    normalAction_->setText(tr("Letra de tamaño &normal"));
    biggerCoversAction_->setText(tr("Portadas &más grandes"));
    smallerCoversAction_->setText(tr("Portadas más p&equeñas"));
    normalCoversAction_->setText(tr("Portadas de &tamaño normal"));
    coverSlider_->setToolTip(tr("Tamaño de las portadas"));
    coverSlider_->setAccessibleName(tr("Tamaño de las portadas"));
    helpMenu_->setTitle(tr("A&yuda"));
    aboutAction_->setText(tr("&Acerca de Libros"));
    filters_->retranslate();
    panel_->retranslate();
    bar_->retranslate();
    if (shown_)
        showChange(shown_->first, shown_->second);
    emit model_->headerDataChanged(Qt::Horizontal, 0, BookModel::ColumnCount - 1);
    updateCount();
}

void MainWindow::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslate();
    // Los traductores e ilustradores llevan su papel detrás del nombre.
    if (event->type() == QEvent::LanguageChange && model_->rowCount() > 0)
        refresh();
    QMainWindow::changeEvent(event);
}

void MainWindow::applyFont()
{
    QFont font = QApplication::font();
    font.setPointSizeF(settings_.fontSize() > 0 ? settings_.fontSize() : systemFont_);
    const Place place(list_);
    if (font != QApplication::font())
        QApplication::setFont(font);
    bar_->setBaseFont(font);
    table_->verticalHeader()->setDefaultSectionSize(QFontMetrics(font).height() + 8);
    fitGrid();
    place.restore();
}

// Reparte el ancho entre las columnas que caben, para no dejar un hueco a la derecha.
void MainWindow::fitGrid()
{
    // Las portadas, según la letra del sistema: cambiar la del programa no las cambia.
    QFont font = QApplication::font();
    if (systemFont_ > 0)
        font.setPointSizeF(systemFont_);
    delegate_->setCoverHeight(QFontMetrics(font).height() * 10 * settings_.coverZoom() / 100);
    const QSize cell = delegate_->cellSize(QFontMetrics(QApplication::font()));
    const int width = list_->viewport()->width();
    const int columns = std::max(1, width / cell.width());
    model_->setCoverHeight(qRound(delegate_->coverSize().height() * list_->devicePixelRatioF()));
    const QSize grid(std::max(cell.width(), (width - 1) / columns), cell.height());
    if (grid != list_->gridSize())
        list_->setGridSize(grid);
}

// En la bienvenida no hay más que un botón (I-1).
void MainWindow::showPage(QWidget *page)
{
    pages_->setCurrentWidget(page);
    menuBar()->setVisible(page == libraryPage_);
    statusBar()->setVisible(page == libraryPage_);
}

void MainWindow::changeFont(int delta)
{
    const int current = settings_.fontSize() > 0 ? settings_.fontSize() : qRound(systemFont_);
    settings_.setFontSize(std::clamp(current + delta, 7, 32));
    applyFont();
}

void MainWindow::resetFont()
{
    settings_.setFontSize(0);
    applyFont();
}

void MainWindow::setCoverZoom(int percent)
{
    settings_.setCoverZoom(percent);
    const Place place(list_);
    fitGrid();
    place.restore();
}

// Sobre las portadas, las portadas; en lo demás, la letra.
void MainWindow::zoomWheel(QWidget *under, int steps)
{
    if (under == list_ || list_->isAncestorOf(under))
        coverSlider_->setValue(coverSlider_->value() + steps * coverStep);
    else
        changeFont(steps);
}

void MainWindow::setCoverView(bool covers)
{
    settings_.setCoverView(covers);
    coverSlider_->setVisible(covers);
    for (QAction *action : { biggerCoversAction_, smallerCoversAction_, normalCoversAction_ })
        action->setEnabled(covers);
    (covers ? coversAction_ : tableAction_)->setChecked(true);
    // Si la lista estaba escondida, aún no tiene su tamaño: se buscará el libro cuando lo tenga.
    reveal_ = covers && !list_->isVisible();
    if (views_->currentWidget() != emptyPage_)
        views_->setCurrentWidget(covers ? static_cast<QWidget *>(list_) : table_);
    QModelIndex current = list_->currentIndex();
    // En las portadas solo hay una columna: con otra, no se sabe dónde se está.
    if (current.isValid() && current.column() != 0) {
        current = model_->index(current.row(), 0);
        list_->selectionModel()->setCurrentIndex(current, QItemSelectionModel::NoUpdate);
    }
    if (current.isValid())
        static_cast<QAbstractItemView *>(covers ? static_cast<QAbstractItemView *>(list_) : table_)->scrollTo(current);
    if (reveal_) {
        QTimer::singleShot(0, this, [this] {
            reveal_ = false;
            fitGrid();
            revealCurrent();
        });
    }
}

void MainWindow::revealCurrent()
{
    list_->doItemsLayout();
    if (const QModelIndex current = list_->currentIndex(); current.isValid())
        list_->scrollTo(current);
}

// --- Colecciones ---------------------------------------------------------------------------

void MainWindow::addFolder()
{
    const QString path = askFolder();
    if (!path.isEmpty())
        library_.addFolder(path);
}

void MainWindow::showCollectionMenu(const QPoint &position)
{
    QMenu menu(this);
    menu.addAction(updateAction_);
    menu.addAction(moveAction_);
    menu.addAction(removeAction_);
    const bool one = filters_->selectedCollection().has_value();
    moveAction_->setEnabled(one);
    removeAction_->setEnabled(one);
    menu.exec(position);
}

void MainWindow::removeSelectedCollection()
{
    const std::optional<Collection> collection = filters_->selectedCollection();
    if (!collection)
        return;
    // I-6: se dice expresamente que los ficheros no se tocan.
    if (askConfirmation(tr("¿Quitar «%1» del programa?\n\nLos libros no se borran: siguen en su carpeta. Solo se "
                           "olvida lo que el programa sabía de ellos, también tus correcciones.")
                            .arg(collection->name),
            tr("Quitar"))) {
        filters_->requireExplicitCollection();
        library_.removeCollection(collection->id);
    }
}

void MainWindow::moveSelectedCollection()
{
    const std::optional<Collection> collection = filters_->selectedCollection();
    if (!collection)
        return;
    const QString path = askFolder();
    if (!path.isEmpty())
        library_.moveCollection(collection->id, path);
}

// --- Diálogos -------------------------------------------------------------------------------

void MainWindow::showPreferences()
{
    // Solo se pregunta por los formatos que hay y que se pueden abrir con más de un programa.
    QList<FormatViewers> choices;
    const QMap<QString, QList<Viewer>> viewers = opener_.viewers(formats_);
    for (const QString &format : std::as_const(formats_)) {
        if (viewers.value(format).size() > 1)
            choices.append({ format, viewers.value(format), settings_.viewer(format) });
    }
    PreferencesDialog dialog(settings_.language(), settings_.fontSize(), choices, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    for (const FormatViewers &choice : std::as_const(choices))
        settings_.setViewer(choice.format, dialog.viewer(choice.format));
    settings_.setFontSize(dialog.fontSize());
    applyFont();
    if (dialog.language() != settings_.language()) {
        settings_.setLanguage(dialog.language());
        if (applyLanguage)
            applyLanguage(dialog.language());
    }
}

// Lo que se está viendo: sin nada escrito ni filtrado, todos los libros.
void MainWindow::exportList()
{
    const QString path = askSaveFile();
    if (path.isEmpty())
        return;
    const bool json = path.endsWith(QLatin1String(".json"), Qt::CaseInsensitive);
    // Las hojas de cálculo separan las columnas con punto y coma donde los decimales llevan coma.
    const QChar separator = QLocale().decimalPoint() == QLatin1String(",") ? QLatin1Char(';') : QLatin1Char(',');
    library_.exportTo(model_->works(), path, json ? ExportFormat::Json : ExportFormat::Csv, separator);
}

void MainWindow::showBackups(const QList<Backup> &backups)
{
    auto *dialog = new BackupsDialog(backups, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &BackupsDialog::restoreRequested, this,
        [this](const Backup &backup) { confirmRestore(QString(), backup); });
    dialog->open();
}

bool MainWindow::confirmRestore(const QString &reason, const Backup &backup)
{
    QString text = (backup.aside
            ? tr("¿Volver al catálogo que había el %1?\n\nLas correcciones hechas después de esa fecha dejarán de "
                 "verse. El catálogo de ahora no se borra: se aparta en su misma carpeta. Los libros no se tocan.")
            : tr("¿Recuperar la copia de seguridad del %1?\n\nLas correcciones hechas después de esa fecha dejarán de "
                 "verse. El catálogo de ahora no se borra: se aparta en su misma carpeta. Los libros no se tocan."))
                       .arg(backupDate(backup));
    if (!reason.isEmpty())
        text.prepend(reason + QStringLiteral("\n\n"));
    if (!requestRestore || !askConfirmation(text, tr("&Recuperar")))
        return false;
    requestRestore(backup.path);
    return true;
}

void MainWindow::showIssues(const QList<Issue> &issues)
{
    auto *dialog = new IssuesDialog(library_, issues, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->confirm = [this](const QString &text, const QString &button) { return askConfirmation(text, button); };
    connect(dialog, &IssuesDialog::showRequested, this,
        [this](qint64 file) { library_.prepareOpen(file, OpenMode::ShowInFolder); });
    dialog->open();
}

void MainWindow::showAbout()
{
    const QString version = tr("Versión %1").arg(QCoreApplication::applicationVersion());
    const QString author = tr("Desarrollado por Manuel Arias Calleja");
    const QString summary = tr("Catálogo de libros electrónicos en Qt6 + C++20.");

    auto *box = new QMessageBox(this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setWindowTitle(tr("Acerca de"));
    // La foto crece con la letra, sin quitarle el sitio al texto, y en las pantallas densas no se estira.
    const double scale = systemFont_ > 0 ? QApplication::font().pointSizeF() / systemFont_ : 1.0;
    const double density = devicePixelRatioF();
    const double photoWidth = std::min(160 * scale, screen()->availableGeometry().width() / 4.0);
    QPixmap photo = QPixmap(QStringLiteral(":/icons/manuel-arias-calleja.jpg"))
                        .scaledToWidth(qRound(photoWidth * density), Qt::SmoothTransformation);
    photo.setDevicePixelRatio(density);
    box->setIconPixmap(photo);
    box->setTextFormat(Qt::RichText);
    box->setText(QStringLiteral("<h3>Libros</h3><p>%1</p><p>%2</p><p>%3</p>").arg(version, author, summary));
    box->addButton(tr("Aceptar"), QMessageBox::AcceptRole);
    // QMessageBox decide el ancho del texto a la medida de la letra normal: con una grande partiría
    // las frases. Lo que respeta es el mínimo de su rejilla.
    if (auto *grid = qobject_cast<QGridLayout *>(box->layout())) {
        const QFontMetrics metrics(box->font());
        int text = 0;
        for (const QString &line : { version, author, summary })
            text = std::max(text, metrics.horizontalAdvance(line));
        // Los márgenes no dependen de la letra: con una pequeña, la medida de la letra no bastaría.
        const int width = qRound(photo.deviceIndependentSize().width()) + text + metrics.height() * 2 + 80;
        grid->addItem(new QSpacerItem(width, 0, QSizePolicy::Minimum, QSizePolicy::Fixed), grid->rowCount(), 0, 1,
            grid->columnCount());
    }
    box->open();
}

// --- Corregir -------------------------------------------------------------------------------

QList<qint64> MainWindow::selectedWorks() const
{
    QList<qint64> ids;
    const QList<int> rows = selectedRowsOf(list_->selectionModel());
    ids.reserve(rows.size());
    for (const int row : rows)
        ids << model_->workId(row);
    return ids;
}

void MainWindow::updateActions()
{
    const qsizetype count = selectedRowsOf(list_->selectionModel()).size();
    for (QAction *action : { copyAction_, convertAction_, editAction_, confirmAction_, resetAction_ })
        action->setEnabled(count > 0);
    groupAction_->setEnabled(count > 1);
    splitAction_->setEnabled(count == 1);
    forgetMenu_->setEnabled(!filters_->savedSearches().isEmpty());
}

void MainWindow::showBookMenu(const QPoint &position)
{
    updateActions();
    if (selectedWorks().isEmpty())
        return;
    QMenu menu(this);
    menu.addActions({ copyAction_, convertAction_ });
    menu.addSeparator();
    menu.addActions({ editAction_, confirmAction_, resetAction_ });
    menu.addSeparator();
    menu.addActions({ groupAction_, splitAction_ });
    menu.exec(position);
}

void MainWindow::copySelected()
{
    // Los que hay elegidos ahora: la lista puede cambiar mientras se buscan los eReaders.
    copyWanted_ = selectedWorks();
    if (!copyWanted_.isEmpty())
        library_.loadDevices();
}

void MainWindow::showCopy(const QList<Device> &devices, const QList<qint64> &workIds)
{
    if (devices.isEmpty()) {
        showError(tr("No se ha encontrado ningún eReader.\n\nConéctalo con su cable y enciéndelo. Si pregunta si quieres "
                     "conectarlo al ordenador, di que sí. Espera unos segundos y vuelve a intentarlo.\n\nAlgunos modelos "
                     "recientes no se conectan como una memoria, y el programa todavía no puede copiar en ellos."));
        return;
    }
    auto *dialog = new CopyDialog(library_, devices, workIds, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->open();
}

void MainWindow::convertSelected()
{
    const QList<qint64> ids = selectedWorks();
    if (ids.isEmpty())
        return;
    // Donde la última vez; si no la hay, o ya no se puede usar, entre los documentos.
    QStringList folders { settings_.conversionFolder() };
    for (const auto location : { QStandardPaths::DocumentsLocation, QStandardPaths::HomeLocation }) {
        if (const QString place = QStandardPaths::writableLocation(location); !place.isEmpty())
            folders << place;
    }
    auto *dialog = new ConvertDialog(library_, ids, folders, tr("Libros convertidos"), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &ConvertDialog::folderUsed, this,
        [this](const QString &folder) { settings_.setConversionFolder(folder); });
    connect(dialog, &ConvertDialog::showRequested, this, [this](const QString &file) {
        if (!opener_.showInFolder(file))
            report(tr("No se ha podido abrir la carpeta del libro."));
    });
    dialog->open();
}

void MainWindow::editSelected()
{
    const QList<qint64> ids = selectedWorks();
    if (ids.isEmpty()
        || !confirmMany(tr("Vas a corregir %Ln libro(s) a la vez. ¿Quieres seguir?", nullptr, int(ids.size())), ids.size(), manyToEdit))
        return;
    editWanted_ = ids;
    library_.loadBooks(ids);
}

void MainWindow::showEditor(const QList<BookView> &books)
{
    auto *dialog = new EditDialog(books, filters_->languages(), this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &EditDialog::accepted, this, [this, dialog] {
        const BookEdit edit = dialog->edit();
        if (edit.isEmpty())
            return;
        willChange();
        library_.edit(dialog->workIds(), edit);
    });
    connect(dialog, &EditDialog::resetRequested, this, [this](const QList<qint64> &ids) {
        willChange();
        library_.reset(ids);
    });
    dialog->open();
}

bool MainWindow::confirmMany(const QString &question, qsizetype count, qsizetype many)
{
    return count <= many || askConfirmation(question, tr("Seguir"));
}

bool MainWindow::isPanelCurrent() const
{
    return panel_->isShowingSelection() ? selectedRowsOf(list_->selectionModel()).size() > 1
                                        : panel_->workId() && panel_->workId() == chosenWork();
}

void MainWindow::confirmSelected()
{
    const QList<qint64> ids = selectedWorks();
    if (!confirmMany(tr("Vas a dar por buenos los datos de %Ln libro(s). ¿Quieres seguir?", nullptr, int(ids.size())), ids.size(), manyToEdit))
        return;
    willChange();
    library_.confirm(ids);
}

void MainWindow::resetSelected()
{
    const QList<qint64> ids = selectedWorks();
    if (!confirmMany(tr("Vas a quitar tus correcciones de %Ln libro(s). ¿Quieres seguir?", nullptr, int(ids.size())), ids.size(), manyToGroup))
        return;
    willChange();
    library_.reset(ids);
}

void MainWindow::groupSelected()
{
    const QList<qint64> ids = selectedWorks();
    if (ids.size() < 2
        || !confirmMany(tr("Vas a decir que %Ln libro(s) son uno solo. ¿Quieres seguir?", nullptr, int(ids.size())), ids.size(), manyToGroup))
        return;
    willChange();
    library_.group({ ids });
}

void MainWindow::splitCurrent()
{
    if (const qint64 id = chosenWork()) {
        willChange();
        library_.split(id);
    }
}

// Lo que se ve que se va a deshacer, y no lo que sea lo último cuando llegue la orden.
void MainWindow::undo()
{
    if (!undoable_)
        return;
    willChange();
    library_.undo(undoable_->id);
}

void MainWindow::redo()
{
    if (!redoable_)
        return;
    willChange();
    library_.redo(redoable_->id);
}

// De uno en uno, aunque lleguen varios mientras se lee el primero.
void MainWindow::report(const QString &problem)
{
    if (problems_.contains(problem))
        return;
    problems_ << problem;
    if (reporting_)
        return;
    reporting_ = true;
    const QPointer<MainWindow> self(this);
    while (self && !problems_.isEmpty()) {
        showError(QString(problems_.first()));
        if (self)
            problems_.removeFirst();
    }
    if (self)
        reporting_ = false;
}

void MainWindow::showDuplicates(const QList<DuplicateGroup> &groups)
{
    auto *dialog = new DuplicatesDialog(library_, groups, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &DuplicatesDialog::groupRequested, this, [this](const QList<QList<qint64>> &ids) {
        showNotice(tr("Agrupando los libros…"));
        willChange();
        library_.group(ids);
    });
    connect(dialog, &DuplicatesDialog::rejectRequested, this,
        [this](const QList<QList<qint64>> &ids) { library_.reject(ids); });
    connect(dialog, &DuplicatesDialog::cleanupRequested, this, [this](const QList<QList<qint64>> &ids) {
        cleanupWanted_ = true;
        library_.loadRepeated(ids);
    });
    connect(dialog, &DuplicatesDialog::showRequested, this, [this, dialog](qint64 id) {
        dialog->reject();
        showWork(id);
    });
    dialog->open();
}

void MainWindow::showCleanup(const QList<RepeatedBook> &books)
{
    auto *dialog = new CleanupDialog(library_, books, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->confirm = [this](const QString &text, const QString &button) { return askConfirmation(text, button); };
    dialog->open();
}

void MainWindow::showAuthors()
{
    if (!authors_) {
        authors_ = new AuthorsDialog(this);
        authors_->setAttribute(Qt::WA_DeleteOnClose);
        connect(authors_, &AuthorsDialog::mergeRequested, this,
            [this](qint64 into, const QList<qint64> &others, const QString &name) {
                library_.mergeAuthors(into, others, name);
            });
        connect(authors_, &AuthorsDialog::renameRequested, this,
            [this](qint64 id, const QString &name) { library_.renameAuthor(id, name); });
        connect(authors_, &AuthorsDialog::showRequested, this, [this](const AuthorInfo &author) {
            setSearchText({});
            filters_->filterByAuthor({ author.id, author.name });
        });
    }
    library_.loadAuthors();
    authors_->open();
}

// Enseña un libro aunque ahora no esté en la lista.
void MainWindow::showWork(qint64 workId)
{
    wantedWork_ = workId;
    if (model_->rowOf(workId) >= 0) {
        search();
        return;
    }
    setSearchText({});
    filters_->clear();
}

void MainWindow::showChange(const Change &change, bool undone)
{
    // Lo que se ha borrado del todo no se puede deshacer: ni se ofrece.
    const bool forGood = removesFiles(change.type) && change.lost == change.count;
    bar_->showChange(describe(change, undone),
        undone        ? ScanBar::Link::Redo
            : forGood ? ScanBar::Link::None
                      : ScanBar::Link::Undo);
    shown_ = { change, undone };
}

void MainWindow::showNotice(const QString &text)
{
    shown_.reset();
    bar_->showChange(text, ScanBar::Link::None);
}

void MainWindow::onChanged(const Change &change, bool undone)
{
    showChange(change, undone);
    if (filters_->author())
        library_.followAuthor(*filters_->author());
    // Al agrupar, el libro que se estaba viendo puede ser ahora parte de otro. El de un fichero con algún problema que se
    // ha quitado, en cambio, no estará.
    const bool gone = change.type == ChangeType::DiscardFaulty && !undone;
    if (change.work && !gone && selectionStamp_ == askedAt_)
        wantedWork_ = change.work;
    refresh();
    library_.loadDuplicates();
    if (authors_)
        library_.loadAuthors();
}

QString MainWindow::describe(const Change &change, bool undone) const
{
    const int n = change.count;
    QString text;
    switch (change.type) {
    case ChangeType::Edit:
        text = n == 1 ? tr("Corregido «%1».").arg(change.name) : tr("Corregidos %Ln libro(s).", nullptr, n);
        break;
    case ChangeType::Confirm:
        text = tr("Dados por buenos los datos de %Ln libro(s).", nullptr, n);
        break;
    case ChangeType::Reset:
        text = tr("Vuelto a los datos del fichero en %Ln libro(s).", nullptr, n);
        break;
    case ChangeType::Group:
        text = n == 1 ? tr("Agrupado «%1».").arg(change.name) : tr("Hechos %Ln grupo(s) de libros.", nullptr, n);
        break;
    case ChangeType::Split:
        text = tr("Separado «%1».").arg(change.name);
        break;
    case ChangeType::Reject:
        text = tr("Anotado que no son el mismo libro.");
        break;
    case ChangeType::MergeAuthors:
        text = tr("Unidos %Ln autor(es) en «%1».", nullptr, n).arg(change.name);
        break;
    case ChangeType::RenameAuthor:
        text = tr("Cambiado el nombre de «%1».").arg(change.name);
        break;
    case ChangeType::SaveSearch:
        text = tr("Guardada la búsqueda «%1».").arg(change.name);
        break;
    case ChangeType::DeleteSearch:
        text = tr("Olvidada la búsqueda «%1».").arg(change.name);
        break;
    case ChangeType::Discard:
        text = tr("Quitado(s) %Ln fichero(s) repetido(s).", nullptr, n);
        break;
    case ChangeType::DiscardFaulty:
        text = tr("Quitado(s) %Ln fichero(s) con algún problema.", nullptr, n);
        break;
    }
    return undone ? tr("Deshecho: %1").arg(text) : text;
}

void MainWindow::saveCurrentSearch()
{
    const QString name = askText(tr("¿Cómo quieres llamar a esta búsqueda?"), search_->text().simplified());
    if (name.isEmpty())
        return;
    const QList<SavedSearch> &saved = filters_->savedSearches();
    const bool taken = std::any_of(saved.cbegin(), saved.cend(),
        [&](const SavedSearch &s) { return s.name.compare(name, Qt::CaseInsensitive) == 0; });
    if (taken && !askConfirmation(tr("Ya hay una búsqueda guardada que se llama «%1». ¿Quieres poner esta en su lugar?").arg(name), tr("Cambiarla")))
        return;
    QJsonObject json = filters_->toJson();
    json.insert(QStringLiteral("texto"), search_->text());
    json.insert(QStringLiteral("orden"), order_->currentIndex());
    library_.saveSearch(name, QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact)));
}

void MainWindow::applySavedSearch(const SavedSearch &saved)
{
    library_.prepareSearch(QJsonDocument::fromJson(saved.data.toUtf8()).object());
}

void MainWindow::fillForgetMenu()
{
    forgetMenu_->clear();
    const QList<SavedSearch> &saved = filters_->savedSearches();
    for (const SavedSearch &search : saved)
        forgetMenu_->addAction(withoutMnemonic(search.name), this, [this, id = search.id] { library_.deleteSearch(id); });
}

// Lo mismo que la lista del panel: los textos y lo elegido salen de ella.
void MainWindow::fillReviewMenu()
{
    reviewMenu_->clear();
    QComboBox *box = filters_->maintenanceBox();
    for (int i = 0; i < box->count(); ++i) {
        QAction *action = reviewMenu_->addAction(box->itemText(i), this, [box, i] { box->setCurrentIndex(i); });
        action->setCheckable(true);
        action->setChecked(i == box->currentIndex());
    }
}

// --- Búsqueda -------------------------------------------------------------------------------

// Sin buscar: quien lo cambia va a hacerlo, con algo más. Con las señales cortadas, la «x» de borrar no se enteraría.
void MainWindow::setSearchText(const QString &text)
{
    const QScopedValueRollback setting(settingText_, true);
    search_->setText(text);
}

void MainWindow::search()
{
    searchTimer_.stop();
    SearchQuery query;
    query.text = search_->text();
    query.order = static_cast<SortOrder>(order_->currentData().toInt());
    query.filter = filters_->filter();
    keepPlace_ = false;
    ticket_ = library_.search(query);
}

void MainWindow::refresh()
{
    search();
    keepPlace_ = true;
    catalogChanged_ = true; // hasta que llegue una respuesta, aunque antes se pida otra búsqueda
    library_.loadFacets();
}

void MainWindow::onResults(quint64 ticket, const QList<qint64> &ids)
{
    if (ticket != ticket_)
        return;
    const qint64 wanted = std::exchange(wantedWork_, 0);
    const qint64 previous = currentWork();
    const qint64 current = wanted ? wanted : previous;
    const QList<qint64> chosen = wanted ? QList<qint64> { wanted } : selectedWorks();
    const bool keep = keepPlace_;
    QAbstractItemView *view = settings_.coverView() ? static_cast<QAbstractItemView *>(list_) : table_;
    const int scroll = view->verticalScrollBar()->value();
    QItemSelectionModel *selection = list_->selectionModel();
    restoring_ = true;
    {
        // Al cambiar la lista, la vista pierde los libros elegidos: se vuelven a poner después y
        // solo entonces se actualiza la ficha.
        const QSignalBlocker blocker(selection);
        model_->setResults(ids);
        if (catalogChanged_)
            model_->invalidate();
        catalogChanged_ = false;
    }
    views_->setCurrentWidget(ids.isEmpty() ? emptyPage_ : static_cast<QWidget *>(view));

    // Los mismos que había elegidos, ni uno más; seguidos, de una vez.
    QList<int> rows;
    for (const qint64 id : chosen) {
        if (const int row = model_->rowOf(id); row >= 0)
            rows << row;
    }
    std::sort(rows.begin(), rows.end());
    QItemSelection selected;
    for (qsizetype i = 0; i < rows.size();) {
        qsizetype last = i;
        while (last + 1 < rows.size() && rows[last + 1] == rows[last] + 1)
            ++last;
        selected.append(QItemSelectionRange(model_->index(rows[i], 0), model_->index(rows[last], BookModel::ColumnCount - 1)));
        i = last + 1;
        if (selected.size() > maxRanges) {
            selected.clear();
            break;
        }
    }
    const int row = model_->rowOf(current);
    if (row >= 0)
        selection->setCurrentIndex(model_->index(row, 0), QItemSelectionModel::NoUpdate);
    selection->select(selected, QItemSelectionModel::ClearAndSelect);
    restoring_ = false;
    onCurrentChanged();

    if (keep && (row < 0 || current == previous))
        view->verticalScrollBar()->setValue(scroll);
    else if (row >= 0 && !selected.isEmpty())
        view->scrollTo(model_->index(row, 0));
    else
        view->scrollToTop();
    updateCount();
}

void MainWindow::updateCount()
{
    const int count = model_->rowCount();
    const bool everything = search_->text().trimmed().isEmpty() && !filters_->hasFilter();
    bar_->setCount(everything ? tr("%Ln libro(s)", nullptr, count) : tr("%Ln libro(s) encontrado(s)", nullptr, count));
}

void MainWindow::onCurrentChanged()
{
    if (restoring_)
        return;
    const int count = int(selectedRowsOf(list_->selectionModel()).size());
    const qint64 id = chosenWork();
    if (count > 1) {
        panel_->showSelection(count);
    } else if (id) {
        // Los botones de varios no son para uno; la ficha de otro, en un momento se cambia.
        if (panel_->isShowingSelection())
            panel_->setWaiting();
        library_.loadBook(id);
        waitTimer_.start();
    } else {
        panel_->clear();
    }
    updateActions();
}

void MainWindow::openCurrent()
{
    const qint64 id = chosenWork();
    // La ficha puede no haber llegado todavía, si se ha pulsado muy deprisa.
    if (id && panel_->workId() == id && panel_->selectedFile())
        library_.prepareOpen(panel_->selectedFile(), OpenMode::Read);
}

bool MainWindow::eventFilter(QObject *object, QEvent *event)
{
    // Antes de que la lista se recoloque, para saber qué se estaba mirando; y, si llegan muchos seguidos, una vez.
    if (event->type() == QEvent::Resize && object == list_->viewport() && !resizing_) {
        resizing_ = true;
        // Recién aparecida, lo que tenga a la vista no es lo que se estaba mirando.
        QTimer::singleShot(0, this, [this, place = Place(list_, static_cast<QResizeEvent *>(event)->oldSize()), reveal = reveal_] {
            resizing_ = false;
            fitGrid();
            if (reveal)
                revealCurrent();
            else
                place.restore();
        });
    }
    if (event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (object == search_) {
            // De la caja a la lista con la flecha o con Intro, sin soltar el teclado (I-8).
            if (key->key() == Qt::Key_Down || key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                if (model_->rowCount() > 0) {
                    QWidget *view = views_->currentWidget();
                    view->setFocus();
                    // Al recibir el foco, la vista se sitúa en el primero, pero no lo elige.
                    if (selectedRowsOf(list_->selectionModel()).isEmpty()) {
                        const QModelIndex current = list_->currentIndex();
                        list_->selectionModel()->setCurrentIndex(current.isValid() ? current : model_->index(0, 0),
                            QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                    }
                }
                return true;
            }
            if (key->key() == Qt::Key_Escape) {
                search_->clear();
                return true;
            }
        } else if (object == list_ || object == table_) {
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                openCurrent();
                return true;
            }
            if (key->key() == Qt::Key_Escape) {
                search_->setFocus();
                search_->selectAll();
                return true;
            }
        }
    }
    return QMainWindow::eventFilter(object, event);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    settings_.setGeometry(saveGeometry());
    settings_.setSplitter(splitter_->saveState());
    QMainWindow::closeEvent(event);
}

} // namespace libros
