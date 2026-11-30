// La biblioteca, para las interfaces gráficas: todo se pide y se responde con señales, porque
// el trabajo se hace en hilos propios y quien llama no espera nunca (NF-7). Los métodos se
// llaman desde el hilo del objeto, y las señales llegan a él.
//
// Hay tres hilos, cada uno con su conexión al catálogo: uno para lo que responde al usuario
// (buscar, filas, ficha), otro para lo que puede tardar (facetas, abrir ficheros, añadir
// colecciones) y otro para escanear.
#pragma once

#include "libros/FormatReader.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"

#include <QObject>
#include <QThread>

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
    // Para el escaneo, si lo hay, y espera a que guarde lo leído.
    ~Library() override;

    QString catalogPath() const { return catalogPath_; }
    const ReaderRegistry &readers() const { return *readers_; }

    void open();

    // Solo se responde a la última búsqueda pedida: las anteriores ya no interesan.
    quint64 search(const SearchQuery &query);
    void loadRows(const QList<qint64> &workIds);
    void loadBook(qint64 workId);
    void loadFacets();
    void loadIssues();
    // Comprueba que el fichero está antes de abrirlo, por si el disco se ha desconectado.
    void prepareOpen(qint64 fileId, OpenMode mode);

    void addFolder(const QString &path);
    void moveCollection(qint64 id, const QString &path);
    void removeCollection(qint64 id);

    void scanAll();
    void scan(qint64 collectionId);
    void cancelScan();
    bool isScanning() const { return scansPending_ > 0; }

signals:
    void opened(bool hasCollections);
    void openFailed(const QString &message);
    void problem(const QString &message);

    void searchDone(quint64 ticket, const QList<qint64> &workIds);
    void rowsReady(const QList<libros::SearchRow> &rows);
    void bookReady(const libros::BookView &book);
    void bookGone(qint64 workId);
    void facetsReady(const libros::Facets &facets);
    void issuesReady(const QList<libros::Issue> &issues);
    void fileReady(const QString &path, libros::OpenMode mode);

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
    void scanInBackground(qint64 collectionId);
    void finishScan();

    QString catalogPath_;
    std::shared_ptr<const ReaderRegistry> readers_;
    std::atomic<quint64> lastTicket_ { 0 };
    // Cada escaneo lleva su marca de cancelación: cancelar afecta a los pedidos hasta ese
    // momento, en curso o en espera, y no a los que se pidan después.
    std::shared_ptr<std::atomic<bool>> cancel_ = std::make_shared<std::atomic<bool>>(false);
    std::atomic<bool> closing_ { false };
    int scansPending_ = 0;
    QThread threads_[3];
    Worker *quick_ = nullptr;
    Worker *slow_ = nullptr;
    Worker *scanner_ = nullptr;
};

} // namespace libros
