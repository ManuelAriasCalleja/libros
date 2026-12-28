// La biblioteca, para las interfaces gráficas: todo se pide y se responde con señales, porque
// el trabajo se hace en hilos propios y quien llama no espera nunca (NF-7). Los métodos se
// llaman desde el hilo del objeto, y las señales llegan a él.
//
// Hay seis hilos, cada uno con su conexión al catálogo: uno para buscar; otro para lo que se enseña de
// lo encontrado (filas, ficha), que así no espera a una búsqueda lenta; otro para lo que puede tardar
// (facetas, correcciones, añadir colecciones), otro para escanear, otro para ver si un fichero está
// antes de abrirlo y otro para copiar al eReader y para convertir.
#pragma once

#include "libros/Backups.hpp"
#include "libros/Cleanup.hpp"
#include "libros/Convert.hpp"
#include "libros/DeviceCopy.hpp"
#include "libros/Devices.hpp"
#include "libros/Export.hpp"
#include "libros/FormatReader.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"

#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <functional>
#include <memory>

namespace libros {

// Qué se quiere hacer con un fichero.
enum class OpenMode { Read, ShowInFolder };

class Library : public QObject {
    Q_OBJECT

public:
    Library(const QString &catalogPath, std::shared_ptr<const ReaderRegistry> readers, QObject *parent = nullptr);
    // Para el escaneo, la copia y la conversión, si los hay, y espera a que el primero guarde lo leído.
    ~Library() override;

    QString catalogPath() const { return catalogPath_; }
    const ReaderRegistry &readers() const { return *readers_; }

    void open();

    // Solo se responde a la última búsqueda pedida: las anteriores ya no interesan.
    quint64 search(const SearchQuery &query);
    quint64 loadRows(const QList<qint64> &workIds); // un número, para reconocer la respuesta
    // Responde con `authorFollowed`.
    void followAuthor(const NamedRef &author);
    void loadBook(qint64 workId);
    void loadFacets();
    void loadIssues();
    // Comprueba que el fichero está antes de abrirlo, por si el disco se ha desconectado.
    void prepareOpen(qint64 fileId, OpenMode mode);

    // Correcciones: cada una responde con `changed`, y con `problem` si no se puede.
    void loadBooks(const QList<qint64> &workIds); // para corregirlos
    void edit(const QList<qint64> &workIds, const BookEdit &edit);
    void confirm(const QList<qint64> &workIds);
    void reset(const QList<qint64> &workIds);
    void group(const QList<QList<qint64>> &groups);
    void split(qint64 workId);
    void reject(const QList<QList<qint64>> &groups);
    void mergeAuthors(qint64 into, const QList<qint64> &others, const QString &newName = {});
    void renameAuthor(qint64 id, const QString &name);
    void undo(qint64 changeId = 0);
    void redo(qint64 undoneId = 0);
    void loadHistory();
    void loadDuplicates();
    void loadAuthors();

    void loadSavedSearches();
    void saveSearch(const QString &name, const QString &data);
    void deleteSearch(qint64 id);
    // Para aplicarla: responde con `searchPrepared`.
    void prepareSearch(const QJsonObject &data);

    // Las copias de seguridad se hacen solas, al acabar de escanear (NF-9). Recuperar una se hace
    // con la biblioteca cerrada: véase Backups::restore.
    void loadBackups();
    // Responde con `exported`, o con `problem`.
    void exportTo(const QList<qint64> &workIds, const QString &path, ExportFormat format, QChar separator);

    // Los eReaders conectados. Copiar responde siempre con `copyDone`, también si no se puede.
    void loadDevices();
    void copyToDevice(const QList<qint64> &workIds, const Device &device);
    void cancelCopy();
    // Para las pruebas, que no tienen un eReader. Se cambia antes de pedir nada.
    VolumeLister listVolumes = mountedVolumes;

    // Convertir a EPUB con Calibre, si está instalado. Lo primero dice si lo está, y dónde se guardaría (véase
    // `conversionPlace`). Lo segundo responde siempre con `conversionDone`, también si no se puede; y lo
    // convertido entra en el catálogo.
    void loadConverter(const QStringList &folders, const QString &name);
    void convertToEpub(const QList<qint64> &workIds, const QString &folder);
    void cancelConversion();
    // Hace un solo libro de cada original y su copia, cuando acabe el escaneo que la mete en el catálogo. Es una
    // operación del historial, como `group`, y responde siempre con `copiesJoined`.
    void joinCopies(const QList<ConvertedCopy> &copies);
    // Para las pruebas, que no usan el Calibre de verdad. Se cambia antes de pedir nada.
    ConverterFinder findConverter = installedConverter;

    // Quitar ficheros: los repetidos o, de `loadIssues`, los que tienen algún problema. Lo primero responde con
    // `repeatedReady`: los de esos grupos, o todos. Lo segundo, siempre con `cleanupDone`, también si no se puede.
    void loadRepeated(const QList<QList<qint64>> &groups = {});
    void cleanUp(const QList<Discard> &discards);
    void cancelCleanup();
    // Para las pruebas, que no usan la papelera de verdad. Se cambia antes de pedir nada.
    std::shared_ptr<Trash> trash = systemTrash();

    void addFolder(const QString &path);
    void moveCollection(qint64 id, const QString &path);
    void removeCollection(qint64 id);

    void scanAll();
    void scan(qint64 collectionId);
    void cancelScan();
    bool isScanning() const { return scansPending_ > 0; }

signals:
    void opened(bool hasCollections);
    // `damaged`: el catálogo está estropeado, y tiene sentido recuperar una copia.
    void openFailed(const QString &message, bool damaged);
    void problem(const QString &message);

    void searchDone(quint64 ticket, const QList<qint64> &workIds);
    void rowsReady(const QList<libros::SearchRow> &rows, quint64 request);
    void authorFollowed(const libros::NamedRef &before, const libros::NamedRef &now);
    void bookReady(const libros::BookView &book);
    void bookGone(qint64 workId);
    void facetsReady(const libros::Facets &facets);
    void issuesReady(const QList<libros::Issue> &issues);
    void fileReady(const QString &path, const QString &format, libros::OpenMode mode);

    void booksReady(const QList<libros::BookView> &books);
    // Se ha hecho, o deshecho, una operación: el catálogo ha cambiado.
    void changed(const libros::Change &change, bool undone);
    // Se ha pedido algo que no cambiaba nada.
    void nothingChanged();
    // Lo que se puede deshacer ahora; nada, si `has` es falso.
    void historyReady(bool has, const libros::Change &change);
    // Y lo que se puede rehacer.
    void undoneReady(bool has, const libros::Change &change);
    void duplicatesReady(const QList<libros::DuplicateGroup> &groups);
    void authorsReady(const QList<libros::AuthorInfo> &authors, const QList<QList<qint64>> &similar);
    void savedSearchesReady(const QList<libros::SavedSearch> &searches);
    // `missing`: lo que buscaba y ya no está, si es el caso.
    void searchPrepared(const QJsonObject &data, const QString &missing);

    void backupsReady(const QList<libros::Backup> &backups);
    void backupDone(const QString &path);
    void exported(int books, const QString &path);

    void devicesReady(const QList<libros::Device> &devices);
    void copyProgress(const libros::CopyProgress &progress);
    void copyDone(const libros::CopySummary &summary);

    void converterReady(bool installed, const libros::ConversionPlace &place);
    void conversionProgress(const libros::ConversionProgress &progress);
    void conversionDone(const libros::ConversionSummary &summary);
    void copiesJoined(int joined, int asked);

    void repeatedReady(const QList<libros::RepeatedBook> &books);
    void cleanupProgress(const libros::CleanupProgress &progress);
    void cleanupDone(const libros::CleanupSummary &summary);

    // Ha cambiado la lista de colecciones.
    void collectionsChanged();

    void scanStarted(const QString &collection);
    void scanProgress(const QString &collection, const libros::ScanProgress &progress);
    void scanDone(const QString &collection, const libros::ScanSummary &summary);
    // No queda nada por escanear.
    void scanIdle();

private:
    class Worker;
    using Task = std::function<void(Store &)>;
    void post(Worker *worker, Task task);
    void postWrite(Worker *worker, Task task);
    void write(Worker *worker, const Task &task); // en su hilo
    // De lo que se pide entero cada vez (facetas, repetidos, autores), si se vuelve a pedir antes de que le
    // toque, solo se hace el último: los demás se pisarían, y harían esperar a las correcciones.
    void postLatest(std::atomic<quint64> &latest, Task task);
    // Al rato del último trabajo, para no hacerlo entre una letra y otra de las que se escriben.
    void releaseMemorySoon();
    void change(std::function<int(Store &)> operation);
    void emitHistory(Store &store);
    void emitChanged(Store &store, const std::optional<Change> &change, bool undone);
    // Los que quitan ficheros, o los devuelven, van en el hilo del escaneo y después de pararlo.
    void undoCleanup(qint64 changeId);
    void redoCleanup(qint64 undoneId);
    void scanInBackground(qint64 collectionId);
    void finishScan();
    void backupIfDue();

    QString catalogPath_;
    std::shared_ptr<const ReaderRegistry> readers_;
    std::atomic<quint64> lastTicket_ { 0 };
    // Cada escaneo lleva su marca de cancelación: cancelar afecta a los pedidos hasta ese
    // momento, en curso o en espera, y no a los que se pidan después.
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> copyCancel_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> conversionCancel_ = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> cleanupCancel_ = std::make_shared<std::atomic<bool>>(false);
    std::atomic<bool> closing_ { false };
    int scansPending_ = 0;
    bool backupFailed_ = false; // solo lo usa el hilo del escaneo
    QTimer releaseTimer_;
    std::atomic<bool> releaseQueued_ { false };
    std::atomic<quint64> facetsTicket_ { 0 };
    std::atomic<quint64> duplicatesTicket_ { 0 };
    std::atomic<quint64> authorsTicket_ { 0 };
    QThread threads_[6];
    Worker *searcher_ = nullptr;
    Worker *quick_ = nullptr;
    Worker *slow_ = nullptr;
    Worker *scanner_ = nullptr;
    Worker *opener_ = nullptr;
    Worker *copier_ = nullptr;
    quint64 rowsRequest_ = 0;
    std::atomic<int> waitingWrites_ { 0 }; // lo que el usuario ha pedido guardar y no se ha guardado
    QSet<qint64> queuedScans_;
    QSet<std::pair<qint64, int>> opening_;
};

} // namespace libros
