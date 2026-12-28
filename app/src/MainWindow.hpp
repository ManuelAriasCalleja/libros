// La ventana principal (I-1, I-2).
#pragma once

#include "AuthorsDialog.hpp"
#include "BookModel.hpp"
#include "BookPanel.hpp"
#include "FilterPanel.hpp"
#include "Opener.hpp"
#include "ScanBar.hpp"
#include "Settings.hpp"

#include "libros/Library.hpp"
#include "libros/covers/CoverLoader.hpp"

#include <QComboBox>
#include <QLineEdit>
#include <QListView>
#include <QMainWindow>
#include <QPointer>
#include <QStackedWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>

#include <functional>

class QAction;
class QMenu;
class QSlider;
class QSplitter;

namespace libros {

class CoverDelegate;

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    MainWindow(Library &library, covers::CoverLoader &covers, Settings &settings, Opener &opener,
        QWidget *parent = nullptr);

    // Abre el catálogo y, si hay colecciones, las pone al día (E-10).
    void start();

    // Para las pruebas, que no pueden contestar a un diálogo.
    std::function<QString()> askFolder;
    std::function<bool(const QString &text, const QString &button)> askConfirmation;
    std::function<void(const QString &text)> showError;
    std::function<QString(const QString &text, const QString &value)> askText;
    std::function<QString()> askSaveFile;
    // Lo llama para recuperar una copia de seguridad: quien crea la ventana la cierra, cambia el
    // catálogo y abre otra.
    std::function<void(const QString &backup)> requestRestore;
    // Lo llama al cambiar de idioma; quien crea la ventana instala las traducciones.
    std::function<void(const QString &code)> applyLanguage;

    BookModel *model() const { return model_; }
    QLineEdit *searchBox() const { return search_; }
    QPushButton *welcomeButton() const { return welcomeButton_; }
    FilterPanel *filters() const { return filters_; }
    BookPanel *panel() const { return panel_; }
    ScanBar *scanBar() const { return bar_; }
    QListView *coverList() const { return list_; }
    QTableView *table() const { return table_; }
    QComboBox *orderBox() const { return order_; }
    QSlider *coverSlider() const { return coverSlider_; }
    bool isWelcomeShown() const;
    bool isEmptyResultShown() const;
    qint64 currentWork() const;
    // El elegido, si es uno solo: es el de la ficha, y puede no ser aquel en el que está el teclado.
    qint64 chosenWork() const;
    QList<qint64> selectedWorks() const;
    void setCoverView(bool covers);

protected:
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;

private:
    QWidget *buildWelcome();
    QWidget *buildLibrary();
    void buildMenus();
    void connectLibrary();
    void retranslate();
    void applyFont();
    void changeFont(int delta);
    void resetFont();
    void setCoverZoom(int percent);
    void zoomWheel(QWidget *under, int steps);

    void addFolder();
    void showCollectionMenu(const QPoint &position);
    void removeSelectedCollection();
    void moveSelectedCollection();
    void showPreferences();
    void showIssues(const QList<Issue> &issues);
    void copySelected();
    void showCopy(const QList<Device> &devices, const QList<qint64> &workIds);
    void convertSelected();
    void exportList();
    void showBackups(const QList<Backup> &backups);
    bool confirmRestore(const QString &reason, const Backup &backup);
    void editSelected();
    bool confirmMany(const QString &question, qsizetype count, qsizetype many);
    // La ficha enseña lo elegido: lo que se pulse en ella es para eso.
    bool isPanelCurrent() const;
    // Se va a pedir un cambio: al llegar, se irá al libro cambiado si no se ha elegido otra cosa entretanto.
    void willChange() { askedAt_ = selectionStamp_; }
    void undo();
    void redo();
    void report(const QString &problem);
    void showEditor(const QList<BookView> &books);
    void confirmSelected();
    void resetSelected();
    void groupSelected();
    void splitCurrent();
    void showDuplicates(const QList<DuplicateGroup> &groups);
    void showCleanup(const QList<RepeatedBook> &books);
    void showAuthors();
    void saveCurrentSearch();
    void applySavedSearch(const SavedSearch &search);
    void fillForgetMenu();
    void fillReviewMenu();
    void showBookMenu(const QPoint &globalPosition);
    void showWork(qint64 workId);
    void onChanged(const Change &change, bool undone);
    void showChange(const Change &change, bool undone);
    void showNotice(const QString &text);
    QString describe(const Change &change, bool undone) const;
    void updateActions();
    void showAbout();

    void search();
    void setSearchText(const QString &text);
    // Repite la búsqueda porque el catálogo ha cambiado, sin perder el sitio.
    void refresh();
    void onResults(quint64 ticket, const QList<qint64> &ids);
    void onCurrentChanged();
    void openCurrent();
    void updateCount();
    void showPage(QWidget *page);
    void fitGrid();
    void revealCurrent();

    Library &library_;
    covers::CoverLoader &covers_;
    Settings &settings_;
    Opener &opener_;

    QStackedWidget *pages_;
    QWidget *welcome_;
    QLabel *welcomeText_;
    QPushButton *welcomeButton_;
    QLabel *welcomeNote_;
    QWidget *libraryPage_;
    QLineEdit *search_;
    QComboBox *order_;
    QLabel *orderLabel_;
    QToolButton *coversButton_;
    QToolButton *tableButton_;
    QSlider *coverSlider_;
    CoverDelegate *delegate_;
    QSplitter *splitter_;
    FilterPanel *filters_;
    QStackedWidget *views_;
    QListView *list_;
    QTableView *table_;
    QWidget *emptyPage_;
    QLabel *emptyText_;
    QPushButton *emptyButton_;
    BookPanel *panel_;
    ScanBar *bar_;
    BookModel *model_;

    QMenu *collectionsMenu_;
    QMenu *editMenu_;
    QMenu *forgetMenu_;
    QMenu *reviewMenu_;
    QMenu *viewMenu_;
    QMenu *helpMenu_;
    QAction *addAction_;
    QAction *updateAction_;
    QAction *copyAction_;
    QAction *convertAction_;
    QAction *moveAction_;
    QAction *removeAction_;
    QAction *exportAction_;
    QAction *backupsAction_;
    QAction *preferencesAction_;
    QAction *quitAction_;
    QAction *undoAction_;
    QAction *redoAction_;
    QAction *editAction_;
    QAction *confirmAction_;
    QAction *resetAction_;
    QAction *groupAction_;
    QAction *splitAction_;
    QAction *duplicatesAction_;
    QAction *cleanupAction_;
    QAction *authorsAction_;
    QAction *saveSearchAction_;
    QAction *coversAction_;
    QAction *tableAction_;
    QAction *biggerAction_;
    QAction *smallerAction_;
    QAction *normalAction_;
    QAction *biggerCoversAction_;
    QAction *smallerCoversAction_;
    QAction *normalCoversAction_;
    QAction *aboutAction_;

    QTimer searchTimer_;
    QTimer refreshTimer_;
    quint64 ticket_ = 0;
    bool keepPlace_ = false;      // la respuesta que llega es de un `refresh`
    bool catalogChanged_ = false; // y los datos que se tienen de los libros pueden haber cambiado
    bool restoring_ = false;      // la selección la está cambiando el programa
    quint64 selectionStamp_ = 0;  // crece cada vez que la cambia quien lo usa
    quint64 askedAt_ = 0;
    QTimer waitTimer_;
    QStringList problems_;
    bool reporting_ = false;
    bool resizing_ = false;
    bool reveal_ = false; // hay que poner a la vista el libro actual en cuanto las portadas tengan su tamaño
    bool refreshPending_ = false;
    qint64 issues_ = 0;
    QStringList formats_; // los que hay en el catálogo
    bool issuesWanted_ = false;
    bool duplicatesWanted_ = false;
    bool cleanupWanted_ = false;
    std::optional<DuplicateGroup> duplicatesOf_; // los del libro de la ficha, tal como los da ella
    qint64 duplicatesFor_ = 0;
    QList<qint64> editWanted_;
    bool settingText_ = false;
    std::optional<std::pair<Change, bool>> shown_; // lo que dice la barra que se ha hecho, y si es que se ha deshecho
    QList<qint64> copyWanted_; // los que hay que copiar cuando se sepa qué eReaders hay
    std::optional<Change> undoable_;
    std::optional<Change> redoable_;
    qint64 wantedWork_ = 0; // el que hay que elegir cuando lleguen los resultados
    QPointer<AuthorsDialog> authors_;
    qreal systemFont_ = 0;
};

} // namespace libros
