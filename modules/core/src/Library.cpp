#include "libros/Library.hpp"

#include "NativePath.hpp"
#include "libros/Errors.hpp"

#include <QCoreApplication>

#include <mutex>
#include <system_error>

namespace libros {

// Vive en uno de los hilos y abre ahí su conexión, la primera vez que hace falta.
class Library::Worker : public QObject {
public:
    Worker(const QString &path, std::shared_ptr<std::mutex> opening)
        : path_(path)
        , opening_(std::move(opening))
    {
    }

    Store &store()
    {
        if (!store_) {
            // De uno en uno: el primero crea o migra el catálogo, y los demás lo encuentran hecho.
            const std::lock_guard lock(*opening_);
            store_ = Store::open(path_);
        }
        return *store_;
    }

private:
    QString path_;
    std::shared_ptr<std::mutex> opening_;
    std::unique_ptr<Store> store_;
};

Library::Library(const QString &catalogPath, std::shared_ptr<const ReaderRegistry> readers, QObject *parent)
    : QObject(parent)
    , catalogPath_(catalogPath)
    , readers_(std::move(readers))
{
    const auto opening = std::make_shared<std::mutex>();
    quick_ = new Worker(catalogPath, opening);
    slow_ = new Worker(catalogPath, opening);
    scanner_ = new Worker(catalogPath, opening);
    Worker *const workers[] { quick_, slow_, scanner_ };
    for (int i = 0; i < 3; ++i) {
        workers[i]->moveToThread(&threads_[i]);
        // Se destruye en su hilo, que es donde hay que cerrar su conexión.
        connect(&threads_[i], &QThread::finished, workers[i], &QObject::deleteLater);
        threads_[i].start();
    }
    // Que escanear no quite fuerza a lo que el usuario está haciendo.
    threads_[2].setPriority(QThread::LowPriority);
}

Library::~Library()
{
    closing_ = true;
    *cancel_ = true;
    for (QThread &t : threads_)
        t.quit();
    for (QThread &t : threads_)
        t.wait();
}

void Library::post(Worker *worker, Task task)
{
    QMetaObject::invokeMethod(
        worker,
        [this, worker, task = std::move(task)] {
            if (closing_)
                return;
            try {
                task(worker->store());
            } catch (const Error &e) {
                emit problem(e.message());
            } catch (const std::exception &) {
                emit problem(QCoreApplication::translate("Library", "No se ha podido completar la operación."));
            }
        },
        Qt::QueuedConnection);
}

void Library::open()
{
    QMetaObject::invokeMethod(
        slow_,
        [this] {
            try {
                emit opened(!slow_->store().collections().isEmpty());
            } catch (const Error &e) {
                emit openFailed(e.message());
            } catch (const std::exception &) {
                emit openFailed(QCoreApplication::translate("Library", "No se puede abrir el catálogo de libros."));
            }
        },
        Qt::QueuedConnection);
}

quint64 Library::search(const SearchQuery &query)
{
    const quint64 ticket = ++lastTicket_;
    post(quick_, [this, ticket, query](Store &store) {
        if (ticket != lastTicket_)
            return; // se ha seguido escribiendo
        const QList<qint64> ids = searchIds(store, query);
        if (ticket == lastTicket_)
            emit searchDone(ticket, ids);
    });
    return ticket;
}

void Library::loadRows(const QList<qint64> &workIds)
{
    post(quick_, [this, workIds](Store &store) { emit rowsReady(store.rows(workIds)); });
}

void Library::loadBook(qint64 workId)
{
    post(quick_, [this, workId](Store &store) {
        if (const auto book = store.book(workId))
            emit bookReady(*book);
        else
            emit bookGone(workId);
    });
}

void Library::loadFacets()
{
    post(slow_, [this](Store &store) { emit facetsReady(store.facets()); });
}

void Library::loadIssues()
{
    post(slow_, [this](Store &store) { emit issuesReady(store.issues()); });
}

void Library::prepareOpen(qint64 fileId, OpenMode mode)
{
    post(slow_, [this, fileId, mode](Store &store) {
        const std::optional<FileLocation> location = store.fileLocation(fileId);
        if (!location)
            throw Error(QCoreApplication::translate("Library", "Este libro ya no está en el catálogo."));
        std::error_code error;
        const std::filesystem::path path = toNativePath(location->path);
        if (std::filesystem::exists(path, error)) {
            emit fileReady(location->path, mode);
            return;
        }
        const std::optional<Collection> collection = [&]() -> std::optional<Collection> {
            for (const Collection &c : store.collections()) {
                if (c.name == location->collection)
                    return c;
            }
            return std::nullopt;
        }();
        const bool rootPresent = collection && std::filesystem::exists(toNativePath(collection->root), error);
        throw Error(rootPresent
                ? QCoreApplication::translate(
                    "Library", "Este libro ya no está en su carpeta. Pulsa «Actualizar» para buscarlo de nuevo.")
                : QCoreApplication::translate("Library",
                    "Este libro está en «%1», que ahora no está disponible. Si está en un disco externo o en la "
                    "red, conéctalo y vuelve a intentarlo.")
                      .arg(location->collection));
    });
}

void Library::addFolder(const QString &path)
{
    post(slow_, [this, path](Store &store) {
        const Collection added = store.addCollection({}, path);
        emit collectionsChanged();
        QMetaObject::invokeMethod(this, [this, id = added.id] { scan(id); }, Qt::QueuedConnection);
    });
}

void Library::moveCollection(qint64 id, const QString &path)
{
    post(slow_, [this, id, path](Store &store) {
        store.setCollectionRoot(id, path);
        emit collectionsChanged();
        QMetaObject::invokeMethod(this, [this, id] { scan(id); }, Qt::QueuedConnection);
    });
}

void Library::removeCollection(qint64 id)
{
    // En el hilo del escaneo, y después de pararlo: no se puede quitar una colección mientras
    // se están guardando sus libros. Lo que quedara por escanear se vuelve a pedir.
    const bool interrupted = isScanning();
    cancelScan();
    post(scanner_, [this, id, interrupted](Store &store) {
        store.removeCollection(id);
        emit collectionsChanged();
        if (interrupted)
            QMetaObject::invokeMethod(this, [this] { scanAll(); }, Qt::QueuedConnection);
    });
}

void Library::scanAll()
{
    post(slow_, [this](Store &store) {
        const QList<Collection> all = store.collections();
        for (const Collection &c : all)
            QMetaObject::invokeMethod(this, [this, id = c.id] { scan(id); }, Qt::QueuedConnection);
    });
}

void Library::scan(qint64 collectionId)
{
    ++scansPending_;
    scanInBackground(collectionId);
}

void Library::cancelScan()
{
    *cancel_ = true;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
}

void Library::scanInBackground(qint64 collectionId)
{
    QMetaObject::invokeMethod(
        scanner_,
        [this, collectionId, cancel = cancel_] {
            if (!closing_ && !*cancel) {
                try {
                    Store &store = scanner_->store();
                    // Puede haberse quitado mientras esperaba su turno.
                    if (const std::optional<Collection> collection = store.collection(collectionId)) {
                        emit scanStarted(collection->name);
                        Scanner scanner(store, *readers_);
                        const ScanSummary summary
                            = scanner.scan(collectionId, cancel.get(), [&](const ScanProgress &progress) {
                                  emit scanProgress(collection->name, progress);
                              });
                        emit scanDone(collection->name, summary);
                    }
                } catch (const Error &e) {
                    emit problem(e.message());
                } catch (const std::exception &) {
                    emit problem(QCoreApplication::translate("Library", "No se ha podido leer la carpeta de libros."));
                }
            }
            QMetaObject::invokeMethod(this, [this] { finishScan(); }, Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

void Library::finishScan()
{
    if (--scansPending_ == 0)
        emit scanIdle();
}

} // namespace libros
