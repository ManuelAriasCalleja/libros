#include "MainWindow.hpp"

#include "CoverDelegate.hpp"
#include "IssuesDialog.hpp"
#include "PreferencesDialog.hpp"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QScrollBar>
#include <QSplitter>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

MainWindow::MainWindow(
    Library &library, covers::CoverLoader &covers, Settings &settings, Opener &opener, QWidget *parent)
    : QMainWindow(parent)
    , library_(library)
    , covers_(covers)
    , settings_(settings)
    , opener_(opener)
{
    systemFont_ = QApplication::font().pointSizeF();
    askFolder = [this] {
        return QFileDialog::getExistingDirectory(this, tr("¿En qué carpeta están los libros?"));
    };
    askConfirmation = [this](const QString &text, const QString &button) {
        QMessageBox box(QMessageBox::Question, windowTitle(), text, QMessageBox::NoButton, this);
        QAbstractButton *yes = box.addButton(button, QMessageBox::AcceptRole);
        box.setDefaultButton(box.addButton(tr("Cancelar"), QMessageBox::RejectRole));
        box.exec();
        return box.clickedButton() == yes;
    };
    showError = [this](const QString &text) {
        QMessageBox box(QMessageBox::Information, windowTitle(), text, QMessageBox::NoButton, this);
        box.addButton(tr("Aceptar"), QMessageBox::AcceptRole);
        box.exec();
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

    resize(1180, 760);
    if (!settings_.geometry().isEmpty())
        restoreGeometry(settings_.geometry());
    if (!settings_.splitter().isEmpty())
        splitter_->restoreState(settings_.splitter());
    setCoverView(settings_.coverView());
    {
        // Sin buscar todavía: el catálogo no está abierto.
        const QSignalBlocker blocker(order_);
        order_->setCurrentIndex(std::clamp(settings_.sortOrder(), 0, order_->count() - 1));
    }
    applyFont();
    retranslate();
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

    filters_ = new FilterPanel(page);

    list_ = new QListView(page);
    list_->setModel(model_);
    list_->setItemDelegate(new CoverDelegate(list_));
    list_->setViewMode(QListView::IconMode);
    list_->setResizeMode(QListView::Adjust);
    list_->setMovement(QListView::Static);
    list_->setUniformItemSizes(true);
    list_->setDragEnabled(false); // aquí no se mueve ningún fichero
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setMouseTracking(true);
    list_->viewport()->installEventFilter(this);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);

    table_ = new QTableView(page);
    table_->setModel(model_);
    table_->setSelectionModel(list_->selectionModel());
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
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
    splitter_->addWidget(filters_);
    splitter_->addWidget(views_);
    splitter_->addWidget(panel_);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setStretchFactor(2, 0);
    splitter_->setSizes({ 230, 660, 290 });
    splitter_->setCollapsible(1, false);

    auto *layout = new QVBoxLayout(page);
    layout->addLayout(top);
    layout->addWidget(splitter_, 1);

    connect(search_, &QLineEdit::textChanged, this, [this] { searchTimer_.start(); });
    connect(order_, &QComboBox::currentIndexChanged, this, [this] {
        settings_.setSortOrder(order_->currentIndex());
        search();
    });
    connect(filters_, &FilterPanel::filterChanged, this, &MainWindow::search);
    connect(filters_, &FilterPanel::addFolderRequested, this, &MainWindow::addFolder);
    connect(filters_, &FilterPanel::collectionMenuRequested, this, &MainWindow::showCollectionMenu);
    connect(coversButton_, &QToolButton::clicked, this, [this] { setCoverView(true); });
    connect(tableButton_, &QToolButton::clicked, this, [this] { setCoverView(false); });
    connect(list_->selectionModel(), &QItemSelectionModel::currentChanged, this, &MainWindow::onCurrentChanged);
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
    // Ver lo demás de un autor o de una serie es empezar otra búsqueda.
    connect(panel_, &BookPanel::authorClicked, this, [this](const NamedRef &ref) {
        const QSignalBlocker blocker(search_);
        search_->clear();
        filters_->filterByAuthor(ref);
    });
    connect(panel_, &BookPanel::seriesClicked, this, [this](const NamedRef &ref) {
        const QSignalBlocker blocker(search_);
        search_->clear();
        filters_->filterBySeries(ref);
    });
    connect(panel_, &BookPanel::tagClicked, this, [this](const NamedRef &ref) {
        const QSignalBlocker blocker(search_);
        search_->clear();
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
    moveAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::moveSelectedCollection);
    removeAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::removeSelectedCollection);
    collectionsMenu_->addSeparator();
    preferencesAction_ = collectionsMenu_->addAction(QString(), this, &MainWindow::showPreferences);
    quitAction_ = collectionsMenu_->addAction(QString(), this, &QWidget::close);
    quitAction_->setShortcut(QKeySequence::Quit);
    connect(collectionsMenu_, &QMenu::aboutToShow, this, [this] {
        const bool one = filters_->selectedCollection().has_value();
        moveAction_->setEnabled(one);
        removeAction_->setEnabled(one);
    });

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
    biggerAction_ = viewMenu_->addAction(QString(), this, [this] { changeFont(+1); });
    biggerAction_->setShortcuts({ QKeySequence(Qt::CTRL | Qt::Key_Plus), QKeySequence(Qt::CTRL | Qt::Key_Equal) });
    smallerAction_ = viewMenu_->addAction(QString(), this, [this] { changeFont(-1); });
    smallerAction_->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Minus));

    helpMenu_ = menuBar()->addMenu(QString());
    aboutAction_ = helpMenu_->addAction(QString(), this, &MainWindow::showAbout);

    auto *find = new QAction(this);
    find->setShortcut(QKeySequence::Find);
    connect(find, &QAction::triggered, this, [this] {
        search_->setFocus();
        search_->selectAll();
    });
    addAction(find);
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
        library_.scanAll();
    });
    connect(&library_, &Library::openFailed, this, [this](const QString &message) {
        showError(message);
        close();
    });
    connect(&library_, &Library::problem, this, [this](const QString &message) { showError(message); });
    connect(&library_, &Library::collectionsChanged, this, [this] {
        if (pages_->currentWidget() != libraryPage_) {
            showPage(libraryPage_);
            search_->setFocus();
        }
        refresh();
    });
    connect(&library_, &Library::searchDone, this, &MainWindow::onResults);
    connect(&library_, &Library::bookReady, this, [this](const BookView &book) {
        if (book.workId == currentWork())
            panel_->showBook(book);
    });
    connect(&library_, &Library::bookGone, this, [this](qint64 id) {
        if (id == currentWork())
            panel_->clear();
    });
    connect(&library_, &Library::facetsReady, this, [this](const Facets &facets) {
        issues_ = facets.issues;
        bar_->setIssues(issues_);
        // Si se ha quitado la última colección, se vuelve al principio.
        if (facets.collections.isEmpty() && !library_.isScanning()) {
            showPage(welcome_);
        }
        const SearchFilter before = filters_->filter();
        filters_->setFacets(facets);
        // Lo que se estaba filtrando puede haber dejado de existir.
        if (before.collectionId != filters_->filter().collectionId || before.folder != filters_->filter().folder)
            search();
    });
    connect(&library_, &Library::issuesReady, this, [this](const QList<Issue> &issues) {
        if (issuesWanted_)
            showIssues(issues);
        issuesWanted_ = false;
    });
    connect(&library_, &Library::fileReady, this, [this](const QString &path, OpenMode mode) {
        if (mode == OpenMode::Read && !opener_.open(path))
            showError(tr("No hay ningún programa instalado que abra este tipo de libro."));
        else if (mode == OpenMode::ShowInFolder && !opener_.showInFolder(path))
            showError(tr("No se ha podido abrir la carpeta del libro."));
    });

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
        if (refreshPending_)
            refresh();
        else
            library_.loadFacets();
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

// --- Textos y letra ----------------------------------------------------------------------

void MainWindow::retranslate()
{
    setWindowTitle(tr("Libros"));
    welcomeText_->setText(QStringLiteral("<h2>%1</h2><p>%2</p>")
            .arg(tr("Tus libros, en un solo sitio").toHtmlEscaped(),
                tr("Elige la carpeta donde están y podrás buscarlos todos a la vez.").toHtmlEscaped()));
    welcomeButton_->setText(tr("Añadir carpeta de libros"));
    welcomeNote_->setText(tr("El programa no mueve, cambia ni borra ningún libro."));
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
    moveAction_->setText(tr("&Cambiar de sitio la colección…"));
    removeAction_->setText(tr("&Quitar la colección…"));
    preferencesAction_->setText(tr("&Preferencias…"));
    quitAction_->setText(tr("&Salir"));
    viewMenu_->setTitle(tr("&Ver"));
    coversAction_->setText(tr("&Portadas"));
    tableAction_->setText(tr("&Lista"));
    biggerAction_->setText(tr("Letra más &grande"));
    smallerAction_->setText(tr("Letra más pe&queña"));
    helpMenu_->setTitle(tr("A&yuda"));
    aboutAction_->setText(tr("&Acerca de Libros"));
    filters_->retranslate();
    panel_->retranslate();
    bar_->retranslate();
    emit model_->headerDataChanged(Qt::Horizontal, 0, BookModel::ColumnCount - 1);
    updateCount();
}

void MainWindow::changeEvent(QEvent *event)
{
    if (event->type() == QEvent::LanguageChange)
        retranslate();
    QMainWindow::changeEvent(event);
}

void MainWindow::applyFont()
{
    QFont font = QApplication::font();
    font.setPointSizeF(settings_.fontSize() > 0 ? settings_.fontSize() : systemFont_);
    if (font != QApplication::font())
        QApplication::setFont(font);
    table_->verticalHeader()->setDefaultSectionSize(QFontMetrics(font).height() + 8);
    fitGrid();
}

// Reparte el ancho entre las columnas que caben, para no dejar un hueco a la derecha.
void MainWindow::fitGrid()
{
    const QSize cell = CoverDelegate::cellSize(QFontMetrics(QApplication::font()));
    const int width = list_->viewport()->width();
    const int columns = std::max(1, width / cell.width());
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

void MainWindow::setCoverView(bool covers)
{
    settings_.setCoverView(covers);
    (covers ? coversAction_ : tableAction_)->setChecked(true);
    if (views_->currentWidget() != emptyPage_)
        views_->setCurrentWidget(covers ? static_cast<QWidget *>(list_) : table_);
    const QModelIndex current = list_->currentIndex();
    if (current.isValid())
        static_cast<QAbstractItemView *>(covers ? static_cast<QAbstractItemView *>(list_) : table_)->scrollTo(current);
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
            tr("Quitar")))
        library_.removeCollection(collection->id);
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
    PreferencesDialog dialog(settings_.language(), settings_.fontSize(), this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    settings_.setFontSize(dialog.fontSize());
    applyFont();
    if (dialog.language() != settings_.language()) {
        settings_.setLanguage(dialog.language());
        if (applyLanguage)
            applyLanguage(dialog.language());
    }
}

void MainWindow::showIssues(const QList<Issue> &issues)
{
    auto *dialog = new IssuesDialog(issues, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    connect(dialog, &IssuesDialog::showRequested, this,
        [this](qint64 file) { library_.prepareOpen(file, OpenMode::ShowInFolder); });
    dialog->open();
}

void MainWindow::showAbout()
{
    showError(tr("Libros %1\n\nBusca en todas tus colecciones de libros a la vez. No mueve, cambia ni borra ningún "
                 "libro.")
                  .arg(QCoreApplication::applicationVersion()));
}

// --- Búsqueda -------------------------------------------------------------------------------

void MainWindow::search()
{
    searchTimer_.stop();
    SearchQuery query;
    query.text = search_->text();
    query.order = static_cast<SortOrder>(order_->currentData().toInt());
    query.filter = filters_->filter();
    catalogChanged_ = false;
    ticket_ = library_.search(query);
}

void MainWindow::refresh()
{
    search();
    catalogChanged_ = true;
    library_.loadFacets();
}

void MainWindow::onResults(quint64 ticket, const QList<qint64> &ids)
{
    if (ticket != ticket_)
        return;
    const qint64 current = currentWork();
    const bool keep = catalogChanged_;
    QAbstractItemView *view = settings_.coverView() ? static_cast<QAbstractItemView *>(list_) : table_;
    const int scroll = view->verticalScrollBar()->value();
    {
        // Al cambiar la lista, la vista pierde el libro elegido: se vuelve a poner después y
        // solo entonces se actualiza la ficha.
        const QSignalBlocker blocker(list_->selectionModel());
        model_->setResults(ids);
        if (keep)
            model_->invalidate();
    }
    views_->setCurrentWidget(ids.isEmpty() ? emptyPage_ : static_cast<QWidget *>(view));
    const int row = model_->rowOf(current);
    if (row >= 0) {
        const QModelIndex index = model_->index(row, 0);
        list_->selectionModel()->setCurrentIndex(
            index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        if (keep) {
            view->verticalScrollBar()->setValue(scroll);
            library_.loadBook(current);
        } else {
            view->scrollTo(index);
        }
    } else {
        list_->selectionModel()->clear();
        panel_->clear();
        if (keep)
            view->verticalScrollBar()->setValue(scroll);
        else
            view->scrollToTop();
    }
    updateCount();
}

void MainWindow::updateCount()
{
    const int count = model_->rowCount();
    const bool everything = search_->text().trimmed().isEmpty() && !filters_->hasFilter();
    const QString number = QLocale().toString(count);
    bar_->setCount(everything ? (count == 1 ? tr("1 libro") : tr("%1 libros").arg(number))
                              : (count == 1 ? tr("1 libro encontrado") : tr("%1 libros encontrados").arg(number)));
}

void MainWindow::onCurrentChanged()
{
    const qint64 id = currentWork();
    if (id)
        library_.loadBook(id);
    else
        panel_->clear();
}

void MainWindow::openCurrent()
{
    const qint64 id = currentWork();
    // La ficha puede no haber llegado todavía, si se ha pulsado muy deprisa.
    if (id && panel_->workId() == id && panel_->selectedFile())
        library_.prepareOpen(panel_->selectedFile(), OpenMode::Read);
}

bool MainWindow::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() == QEvent::Resize && object == list_->viewport())
        QTimer::singleShot(0, this, &MainWindow::fitGrid);
    if (event->type() == QEvent::KeyPress) {
        const auto *key = static_cast<QKeyEvent *>(event);
        if (object == search_) {
            // De la caja a la lista con la flecha o con Intro, sin soltar el teclado (I-8).
            if (key->key() == Qt::Key_Down || key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                if (model_->rowCount() > 0) {
                    QWidget *view = views_->currentWidget();
                    view->setFocus();
                    if (!list_->currentIndex().isValid())
                        list_->selectionModel()->setCurrentIndex(
                            model_->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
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
