#include "libros/Library.hpp"

#include "NativePath.hpp"
#include "libros/Errors.hpp"

#include <QCoreApplication>

#include <algorithm>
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
    copier_ = new Worker(catalogPath, opening);
    Worker *const workers[] { quick_, slow_, scanner_, copier_ };
    for (int i = 0; i < 4; ++i) {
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
    *copyCancel_ = true;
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

void Library::emitHistory(Store &store)
{
    const std::optional<Change> last = store.lastChange();
    emit historyReady(last.has_value(), last.value_or(Change()));
}

// Las correcciones van en el hilo de lo que puede tardar: agrupar miles de libros son segundos.
void Library::change(std::function<int(Store &)> operation)
{
    post(slow_, [this, operation = std::move(operation)](Store &store) {
        if (operation(store) > 0) {
            if (const std::optional<Change> last = store.lastChange())
                emit changed(*last, false);
        }
        emitHistory(store);
    });
}

void Library::loadBooks(const QList<qint64> &workIds)
{
    post(quick_, [this, workIds](Store &store) {
        QList<BookView> books;
        for (const qint64 id : workIds) {
            if (const auto book = store.book(id))
                books.append(*book);
        }
        emit booksReady(books);
    });
}

void Library::edit(const QList<qint64> &workIds, const BookEdit &edit)
{
    change([workIds, edit](Store &store) { return store.editBooks(workIds, edit); });
}

void Library::confirm(const QList<qint64> &workIds)
{
    change([workIds](Store &store) { return store.confirmBooks(workIds); });
}

void Library::reset(const QList<qint64> &workIds)
{
    change([workIds](Store &store) { return store.resetBooks(workIds); });
}

void Library::group(const QList<QList<qint64>> &groups)
{
    change([groups](Store &store) { return store.groupWorks(groups); });
}

void Library::split(qint64 workId)
{
    change([workId](Store &store) { return store.splitWork(workId); });
}

void Library::reject(const QList<QList<qint64>> &groups)
{
    change([groups](Store &store) { return store.rejectGroups(groups); });
}

void Library::mergeAuthors(qint64 into, const QList<qint64> &others)
{
    change([into, others](Store &store) {
        store.mergeAuthors(into, others);
        return 1;
    });
}

void Library::renameAuthor(qint64 id, const QString &name)
{
    change([id, name](Store &store) {
        store.renameAuthor(id, name);
        return 1;
    });
}

void Library::undo()
{
    post(slow_, [this](Store &store) {
        if (const std::optional<Change> change = store.undo())
            emit changed(*change, true);
        emitHistory(store);
    });
}

void Library::loadHistory()
{
    post(slow_, [this](Store &store) { emitHistory(store); });
}

void Library::loadDuplicates()
{
    post(slow_, [this](Store &store) { emit duplicatesReady(store.duplicateGroups()); });
}

void Library::loadAuthors()
{
    post(slow_, [this](Store &store) {
        const QList<AuthorInfo> authors = store.authors();
        emit authorsReady(authors, similarAuthors(authors));
    });
}

void Library::loadSavedSearches()
{
    post(slow_, [this](Store &store) { emit savedSearchesReady(store.savedSearches()); });
}

void Library::saveSearch(const QString &name, const QString &data)
{
    post(slow_, [this, name, data](Store &store) {
        store.saveSearch(name, data);
        emit savedSearchesReady(store.savedSearches());
    });
}

void Library::deleteSearch(qint64 id)
{
    post(slow_, [this, id](Store &store) {
        store.deleteSearch(id);
        emit savedSearchesReady(store.savedSearches());
    });
}

void Library::loadDevices()
{
    post(copier_, [this, volumes = listVolumes](Store &) {
        QList<Device> devices;
        const QList<Volume> all = volumes();
        for (const Volume &volume : all) {
            if (const std::optional<Device> device = identifyDevice(volume))
                devices.append(*device);
        }
        // Los reconocidos, delante.
        std::stable_sort(devices.begin(), devices.end(), [](const Device &a, const Device &b) {
            return a.kind != DeviceKind::Other && b.kind == DeviceKind::Other;
        });
        emit devicesReady(devices);
    });
}

void Library::copyToDevice(const QList<qint64> &workIds, const Device &device)
{
    copyCancel_ = std::make_shared<std::atomic<bool>>(false);
    // Sin `post`: si algo falla, quien espera tiene que saber que ha terminado.
    QMetaObject::invokeMethod(
        copier_,
        [this, workIds, device, volumes = listVolumes, cancel = copyCancel_] {
            if (closing_)
                return;
            CopySummary summary;
            try {
                summary = libros::copyToDevice(copier_->store(), *readers_, device, workIds, volumes, cancel.get(),
                    [this](const CopyProgress &progress) { emit copyProgress(progress); });
            } catch (const std::exception &) {
                summary.stop = CopySummary::Stop::Failed;
            }
            emit copyDone(summary);
        },
        Qt::QueuedConnection);
}

void Library::cancelCopy() { *copyCancel_ = true; }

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
        emitHistory(store); // quitar una colección olvida lo que se podía deshacer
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
