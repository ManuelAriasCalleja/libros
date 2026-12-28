#include "libros/Library.hpp"

#include "Folder.hpp"
#include "libros/Errors.hpp"
#include "libros/Memory.hpp"

#include <QCoreApplication>
#include <QFileInfo>
#include <QScopeGuard>

#include <algorithm>
#include <mutex>

namespace libros {

namespace {
constexpr int releaseDelay = 2000; // milisegundos
constexpr int writeAttempts = 4;    // de diez segundos cada uno, si otro está escribiendo
} // namespace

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
    searcher_ = new Worker(catalogPath, opening);
    quick_ = new Worker(catalogPath, opening);
    slow_ = new Worker(catalogPath, opening);
    scanner_ = new Worker(catalogPath, opening);
    opener_ = new Worker(catalogPath, opening);
    copier_ = new Worker(catalogPath, opening);
    Worker *const workers[] { quick_, slow_, scanner_, opener_, copier_, searcher_ };
    for (int i = 0; i < 6; ++i) {
        workers[i]->moveToThread(&threads_[i]);
        // Se destruye en su hilo, que es donde hay que cerrar su conexión.
        connect(&threads_[i], &QThread::finished, workers[i], &QObject::deleteLater);
        threads_[i].start();
    }
    // Que escanear no quite fuerza a lo que el usuario está haciendo.
    threads_[2].setPriority(QThread::LowPriority);

    releaseTimer_.setSingleShot(true);
    releaseTimer_.setInterval(releaseDelay);
    connect(&releaseTimer_, &QTimer::timeout, this, [this] {
        // En el hilo que no tiene prisa. Si está escaneando, al acabar, y una vez.
        if (releaseQueued_.exchange(true))
            return;
        QMetaObject::invokeMethod(
            scanner_,
            [this] {
                releaseQueued_ = false;
                if (!closing_)
                    releaseFreeMemory();
            },
            Qt::QueuedConnection);
    });
}

Library::~Library()
{
    closing_ = true;
    *cancel_ = true;
    *copyCancel_ = true;
    *conversionCancel_ = true;
    *cleanupCancel_ = true;
    // De uno en uno: SQLite recoge el diario al cerrar la última conexión, y si dos se cierran a la
    // vez, ninguna es la última.
    Worker *const workers[] { quick_, slow_, scanner_, opener_, copier_, searcher_ };
    for (int i = 0; i < 6; ++i) {
        // Detrás de lo que tenga pendiente: las lecturas ya no valen y se saltan, pero lo que el usuario
        // ha corregido se guarda antes de cerrar.
        QThread *thread = &threads_[i];
        QMetaObject::invokeMethod(workers[i], [thread] { thread->quit(); }, Qt::QueuedConnection);
        thread->wait();
    }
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
            releaseMemorySoon();
        },
        Qt::QueuedConnection);
}

// Como `post`, pero de lo que se guarda: se hace aunque se esté cerrando, y si otro programa está
// escribiendo se vuelve a intentar, que lo que ha escrito el usuario no se pierde por eso.
void Library::postWrite(Worker *worker, Task task)
{
    ++waitingWrites_;
    QMetaObject::invokeMethod(
        worker,
        [this, worker, task = std::move(task)] {
            write(worker, task);
            --waitingWrites_;
            releaseMemorySoon();
        },
        Qt::QueuedConnection);
}

void Library::write(Worker *worker, const Task &task)
{
    for (int attempt = 1;; ++attempt) {
        try {
            task(worker->store());
        } catch (const Error &e) {
            if (e.kind() == Error::Kind::Busy && attempt < writeAttempts)
                continue;
            emit problem(e.message());
        } catch (const std::exception &) {
            emit problem(QCoreApplication::translate("Library", "No se ha podido completar la operación."));
        }
        break;
    }
}

void Library::postLatest(std::atomic<quint64> &latest, Task task)
{
    const quint64 ticket = ++latest;
    post(slow_, [&latest, ticket, task = std::move(task)](Store &store) {
        if (ticket == latest)
            task(store);
    });
}

void Library::releaseMemorySoon()
{
    QMetaObject::invokeMethod(
        this, [this] { releaseTimer_.start(); }, Qt::QueuedConnection);
}

void Library::open()
{
    QMetaObject::invokeMethod(
        slow_,
        [this] {
            try {
                emit opened(!slow_->store().collections().isEmpty());
            } catch (const Error &e) {
                emit openFailed(e.message(), e.kind() == Error::Kind::Damaged);
            } catch (const std::exception &) {
                emit openFailed(QCoreApplication::translate("Library", "No se puede abrir el catálogo de libros."), false);
            }
        },
        Qt::QueuedConnection);
}

quint64 Library::search(const SearchQuery &query)
{
    const quint64 ticket = ++lastTicket_;
    post(searcher_, [this, ticket, query](Store &store) {
        if (ticket != lastTicket_)
            return; // se ha seguido escribiendo
        const QList<qint64> ids = searchIds(store, query);
        if (ticket == lastTicket_)
            emit searchDone(ticket, ids);
    });
    return ticket;
}

quint64 Library::loadRows(const QList<qint64> &workIds)
{
    const quint64 request = ++rowsRequest_;
    post(quick_, [this, workIds, request](Store &store) { emit rowsReady(store.rows(workIds), request); });
    return request;
}

void Library::followAuthor(const NamedRef &author)
{
    post(quick_, [this, author](Store &store) { emit authorFollowed(author, store.currentAuthor(author)); });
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
    postLatest(facetsTicket_, [this](Store &store) { emit facetsReady(store.facets()); });
}

void Library::loadIssues()
{
    post(slow_, [this, trash = trash](Store &store) { emit issuesReady(listIssues(store, *trash)); });
}

void Library::prepareOpen(qint64 fileId, OpenMode mode)
{
    // Si ya se ha pedido y no ha contestado, pulsar otra vez no es abrirlo dos veces.
    const std::pair<qint64, int> request { fileId, int(mode) };
    if (opening_.contains(request))
        return;
    opening_.insert(request);
    // Se quita al acabar, y también si no llega a empezar porque no se ha podido abrir el catálogo.
    const std::shared_ptr<void> done(nullptr, [this, request](void *) {
        QMetaObject::invokeMethod(
            this, [this, request] { opening_.remove(request); }, Qt::QueuedConnection);
    });
    // En su propio hilo: una carpeta de red que no contesta no debe parar lo demás.
    post(opener_, [this, fileId, mode, done](Store &store) {
        const std::optional<FileLocation> location = store.fileLocation(fileId);
        if (!location)
            throw Error(QCoreApplication::translate("Library", "Este libro ya no está en el catálogo."));
        const auto isThere = [](const QString &path) {
            const Presence presence = presenceOf(path);
            return presence == Presence::Present || presence == Presence::Forbidden;
        };
        const Presence presence = presenceOf(location->path);
        // Hay carpetas de Windows que no dejan preguntar por un fichero y sí abrirlo.
        if (presence == Presence::Present || (presence == Presence::Forbidden && QFileInfo(location->path).isReadable())) {
            emit fileReady(location->path, location->format, mode);
            return;
        }
        const std::optional<Collection> collection = [&]() -> std::optional<Collection> {
            for (const Collection &c : store.collections()) {
                if (c.name == location->collection)
                    return c;
            }
            return std::nullopt;
        }();
        const bool rootPresent = collection && isThere(collection->root);
        // No poder mirar no es que no esté.
        if (rootPresent && presence != Presence::Missing)
            throw Error(QCoreApplication::translate(
                "Library", "El sistema no deja mirar en la carpeta de este libro. Comprueba que tienes permiso para abrirla."));
        throw Error(rootPresent
                ? QCoreApplication::translate(
                    "Library", "Este libro ya no está en su carpeta. Pulsa «Actualizar» para buscarlo de nuevo.")
                : QCoreApplication::translate("Library",
                    "Este libro está en «%1», que ahora no está disponible. Si está en un disco externo o en la "
                    "red, conéctalo y vuelve a intentarlo.")
                      .arg(location->collection));
    });
}

// Primero el historial: al avisar del cambio salen «Deshacer» y «Rehacer», y ya se tiene que saber qué.
void Library::emitChanged(Store &store, const std::optional<Change> &change, bool undone)
{
    emitHistory(store);
    if (change)
        emit changed(*change, undone);
}

void Library::emitHistory(Store &store)
{
    const std::optional<Change> last = store.lastChange();
    emit historyReady(last.has_value(), last.value_or(Change()));
    const std::optional<Change> undone = store.lastUndone();
    emit undoneReady(undone.has_value(), undone.value_or(Change()));
}

// Las correcciones van en el hilo de lo que puede tardar: agrupar miles de libros son segundos.
void Library::change(std::function<int(Store &)> operation)
{
    postWrite(slow_, [this, operation = std::move(operation)](Store &store) {
        if (operation(store) > 0) {
            emitChanged(store, store.lastChange(), false);
        } else {
            emitHistory(store);
            emit nothingChanged();
        }
    });
}

void Library::loadBooks(const QList<qint64> &workIds)
{
    // En el hilo de las correcciones, detrás de las que estén pendientes: si no, se abrirían con los
    // datos de antes, y guardarlos sería pisarlas.
    post(slow_, [this, workIds](Store &store) {
        QList<BookView> books;
        for (const qint64 id : workIds) {
            if (closing_)
                return;
            if (const auto book = store.book(id, BookDetail::Edit))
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

void Library::mergeAuthors(qint64 into, const QList<qint64> &others, const QString &newName)
{
    change([into, others, newName](Store &store) { return store.mergeAuthors(into, others, newName) ? 1 : 0; });
}

void Library::renameAuthor(qint64 id, const QString &name)
{
    change([id, name](Store &store) { return store.renameAuthor(id, name) ? 1 : 0; });
}

void Library::undo(qint64 changeId)
{
    postWrite(slow_, [this, changeId](Store &store) {
        const std::optional<Change> last = store.lastChange();
        if (last && removesFiles(last->type) && (!changeId || last->id == changeId)) {
            QMetaObject::invokeMethod(this, [this, id = last->id] { undoCleanup(id); }, Qt::QueuedConnection);
            return;
        }
        if (const std::optional<Change> change = store.undo(changeId)) {
            emitChanged(store, change, true);
            if (change->type == ChangeType::SaveSearch || change->type == ChangeType::DeleteSearch)
                emit savedSearchesReady(store.savedSearches());
        } else {
            emitHistory(store);
        }
    });
}

void Library::redo(qint64 undoneId)
{
    postWrite(slow_, [this, undoneId](Store &store) {
        // Pulsado dos veces antes de que se hiciera la primera: la segunda no es nada.
        const std::optional<Change> top = store.lastUndone();
        if (!top || (undoneId && top->id != undoneId)) {
            emitHistory(store);
            return;
        }
        if (removesFiles(top->type)) {
            QMetaObject::invokeMethod(this, [this, id = top->id] { redoCleanup(id); }, Qt::QueuedConnection);
            return;
        }
        try {
            if (const std::optional<Change> change = store.redo(undoneId)) {
                emitChanged(store, change, false);
                if (change->type == ChangeType::SaveSearch || change->type == ChangeType::DeleteSearch)
                    emit savedSearchesReady(store.savedSearches());
            } else {
                emitHistory(store);
                emit nothingChanged();
            }
        } catch (const Error &e) {
            if (e.kind() != Error::Kind::Busy)
                emitHistory(store); // ya no se puede rehacer nada
            throw;
        }
    });
}

void Library::loadHistory()
{
    post(slow_, [this](Store &store) { emitHistory(store); });
}

void Library::loadDuplicates()
{
    postLatest(duplicatesTicket_, [this](Store &store) { emit duplicatesReady(store.duplicateGroups()); });
}

void Library::loadAuthors()
{
    postLatest(authorsTicket_, [this](Store &store) {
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
    change([this, name, data](Store &store) {
        const bool changed = store.saveSearch(name, data);
        emit savedSearchesReady(store.savedSearches());
        return changed ? 1 : 0;
    });
}

void Library::prepareSearch(const QJsonObject &data)
{
    post(quick_, [this, data](Store &store) {
        QString missing;
        const QJsonObject resolved = store.resolveSearch(data, missing);
        emit searchPrepared(resolved, missing);
    });
}

void Library::deleteSearch(qint64 id)
{
    change([this, id](Store &store) {
        const bool changed = store.deleteSearch(id);
        emit savedSearchesReady(store.savedSearches());
        return changed ? 1 : 0;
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
            releaseMemorySoon();
        },
        Qt::QueuedConnection);
}

void Library::cancelCopy() { *copyCancel_ = true; }

void Library::loadConverter(const QStringList &folders, const QString &name)
{
    // Sin `post`, como lo siguiente: quien espera tiene que tener respuesta.
    QMetaObject::invokeMethod(
        copier_,
        [this, folders, name, find = findConverter] {
            if (closing_)
                return;
            const bool installed = find().has_value();
            ConversionPlace place;
            try {
                place = conversionPlace(copier_->store(), folders, name);
            } catch (const std::exception &) {
                // Sin saber dónde están las colecciones no se propone ninguna.
            }
            emit converterReady(installed, place);
        },
        Qt::QueuedConnection);
}

void Library::convertToEpub(const QList<qint64> &workIds, const QString &folder)
{
    conversionCancel_ = std::make_shared<std::atomic<bool>>(false);
    QMetaObject::invokeMethod(
        copier_,
        [this, workIds, folder, find = findConverter, cancel = conversionCancel_] {
            if (closing_)
                return;
            ConversionSummary summary;
            try {
                summary = libros::convertToEpub(copier_->store(), *readers_, find, folder, workIds, cancel.get(),
                    [this](const ConversionProgress &progress) { emit conversionProgress(progress); }, &waitingWrites_);
            } catch (const std::exception &) {
                summary.stop = ConversionSummary::Stop::Failed;
            }
            if (!summary.folder.isEmpty()) {
                // Que el escaneo que haya en marcha deje sitio, como con lo demás que se guarda.
                ++waitingWrites_;
                try {
                    const Collection collection = copier_->store().convertedCollection(summary.folder);
                    summary.collection = collection.name;
                    emit collectionsChanged();
                    QMetaObject::invokeMethod(this, [this, id = collection.id] { scan(id); }, Qt::QueuedConnection);
                } catch (const std::exception &) {
                    summary.collection.clear(); // los ficheros están; la próxima vez se vuelve a intentar
                }
                --waitingWrites_;
            }
            emit conversionDone(summary);
            releaseMemorySoon();
        },
        Qt::QueuedConnection);
}

void Library::cancelConversion() { *conversionCancel_ = true; }

void Library::joinCopies(const QList<ConvertedCopy> &copies)
{
    // En el hilo del escaneo, detrás del que se pidió al convertirlos. Sin `postWrite`: el escaneo le dejaría sitio a
    // algo que está esperando a que él acabe.
    QMetaObject::invokeMethod(
        scanner_,
        [this, copies] {
            int joined = 0;
            write(scanner_, [&](Store &store) {
                joined = store.groupWorks(store.joinableCopies(copies), true);
                if (joined == 0)
                    return;
                emitChanged(store, store.lastChange(), false);
            });
            emit copiesJoined(joined, int(copies.size()));
            releaseMemorySoon();
        },
        Qt::QueuedConnection);
}

void Library::loadRepeated(const QList<QList<qint64>> &groups)
{
    post(slow_,
        [this, groups, trash = trash](Store &store) { emit repeatedReady(repeatedBooks(store, *trash, groups)); });
}

void Library::cleanUp(const QList<Discard> &discards)
{
    cleanupCancel_ = std::make_shared<std::atomic<bool>>(false);
    // Como al quitar una colección: lo que quedara por escanear se vuelve a pedir.
    const bool interrupted = isScanning();
    cancelScan();
    // Sin `post`: si algo falla, quien espera tiene que saber que ha terminado.
    QMetaObject::invokeMethod(
        scanner_,
        [this, discards, interrupted, trash = trash, cancel = cleanupCancel_] {
            if (closing_)
                return;
            CleanupSummary summary;
            try {
                Store &store = scanner_->store();
                summary = libros::cleanUp(store, *trash, *readers_, discards, cancel.get(),
                    [this](const CleanupProgress &progress) { emit cleanupProgress(progress); });
                if (summary.trashed + summary.deleted > 0 && summary.stop != CleanupSummary::Stop::Failed)
                    emitChanged(store, store.lastChange(), false);
            } catch (const Error &e) {
                summary.stop = CleanupSummary::Stop::Failed;
                summary.message = e.message();
            } catch (const std::exception &) {
                summary.stop = CleanupSummary::Stop::Failed;
            }
            emit cleanupDone(summary);
            // Si se ha quitado algo y no se ha podido apuntar, que lo vea el escaneo.
            if (interrupted || (summary.stop == CleanupSummary::Stop::Failed && summary.trashed + summary.deleted > 0))
                QMetaObject::invokeMethod(this, [this] { scanAll(); }, Qt::QueuedConnection);
            releaseMemorySoon();
        },
        Qt::QueuedConnection);
}

void Library::cancelCleanup() { *cleanupCancel_ = true; }

void Library::undoCleanup(qint64 changeId)
{
    const bool interrupted = isScanning();
    cancelScan();
    postWrite(scanner_, [this, changeId, interrupted, trash = trash](Store &store) {
        const auto resume = qScopeGuard([&] {
            if (interrupted)
                QMetaObject::invokeMethod(this, [this] { scanAll(); }, Qt::QueuedConnection);
        });
        // Pulsado dos veces: la segunda no es nada.
        const std::optional<Change> last = store.lastChange();
        if (last && last->id == changeId) {
            int lost = 0;
            const std::optional<Change> change = libros::undoCleanup(store, *trash, changeId, lost);
            emitHistory(store);
            if (change && lost < change->count)
                emit changed(*change, true);
            else
                emit nothingChanged();
            if (lost > 0)
                emit problem(QCoreApplication::translate("Library",
                    "No se han podido recuperar %Ln fichero(s): se borraron del todo, ya no están en la papelera o hay "
                    "otro en su sitio.",
                    nullptr, lost));
        } else {
            emitHistory(store);
        }
    });
}

void Library::redoCleanup(qint64 undoneId)
{
    const bool interrupted = isScanning();
    cancelScan();
    postWrite(scanner_, [this, undoneId, interrupted, trash = trash](Store &store) {
        const auto resume = qScopeGuard([&] {
            if (interrupted)
                QMetaObject::invokeMethod(this, [this] { scanAll(); }, Qt::QueuedConnection);
        });
        const std::optional<Change> top = store.lastUndone();
        if (top && top->id == undoneId) {
            const CleanupSummary summary
                = libros::cleanUp(store, *trash, *readers_, store.discardsToRedo(undoneId), &closing_, {}, undoneId);
            const std::optional<Change> last = store.lastChange();
            emitHistory(store);
            if (last && summary.trashed + summary.deleted > 0 && summary.stop != CleanupSummary::Stop::Failed)
                emit changed(*last, false);
            else
                emit nothingChanged();
            if (summary.stop == CleanupSummary::Stop::Failed)
                emit problem(summary.message);
            if (!summary.kept.isEmpty())
                emit problem(QCoreApplication::translate("Library",
                    "No se han quitado %Ln fichero(s), porque han cambiado o no se puede.", nullptr,
                    int(summary.kept.size())));
        } else {
            emitHistory(store);
        }
    });
}

void Library::addFolder(const QString &path)
{
    postWrite(slow_, [this, path](Store &store) {
        const Collection added = store.addCollection({}, path);
        emit collectionsChanged();
        QMetaObject::invokeMethod(this, [this, id = added.id] { scan(id); }, Qt::QueuedConnection);
    });
}

void Library::moveCollection(qint64 id, const QString &path)
{
    // Como al quitarla: no se le puede cambiar la carpeta a un escaneo en marcha.
    const bool interrupted = isScanning();
    cancelScan();
    postWrite(scanner_, [this, id, path, interrupted](Store &store) {
        store.setCollectionRoot(id, path);
        emit collectionsChanged();
        QMetaObject::invokeMethod(
            this, [this, id, interrupted] { interrupted ? scanAll() : scan(id); }, Qt::QueuedConnection);
    });
}

void Library::removeCollection(qint64 id)
{
    // En el hilo del escaneo, y después de pararlo: no se puede quitar una colección mientras
    // se están guardando sus libros. Lo que quedara por escanear se vuelve a pedir.
    const bool interrupted = isScanning();
    cancelScan();
    postWrite(scanner_, [this, id, interrupted](Store &store) {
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
    // Si ya está pedido y no ha empezado, es el mismo.
    if (queuedScans_.contains(collectionId))
        return;
    queuedScans_.insert(collectionId);
    ++scansPending_;
    scanInBackground(collectionId);
}

void Library::cancelScan()
{
    *cancel_ = true;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    queuedScans_.clear(); // los que esperaban se van a saltar: se pueden volver a pedir
}

void Library::scanInBackground(qint64 collectionId)
{
    QMetaObject::invokeMethod(
        scanner_,
        [this, collectionId, cancel = cancel_] {
            if (!*cancel)
                QMetaObject::invokeMethod(
                    this, [this, collectionId] { queuedScans_.remove(collectionId); }, Qt::QueuedConnection);
            if (!closing_ && !*cancel) {
                try {
                    Store &store = scanner_->store();
                    // Puede haberse quitado mientras esperaba su turno.
                    if (const std::optional<Collection> collection = store.collection(collectionId)) {
                        emit scanStarted(collection->name);
                        Scanner::Options options;
                        options.othersWaiting = [this] { return waitingWrites_ > 0; };
                        Scanner scanner(store, *readers_, options);
                        const ScanSummary summary
                            = scanner.scan(collectionId, cancel.get(), [&](const ScanProgress &progress) {
                                  emit scanProgress(collection->name, progress);
                              });
                        emit scanDone(collection->name, summary);
                        if (summary.finishedCleanup > 0)
                            emitChanged(store, store.lastChange(), false);
                    }
                } catch (const Error &e) {
                    emit problem(e.message());
                } catch (const std::exception &) {
                    emit problem(QCoreApplication::translate("Library", "No se ha podido leer la carpeta de libros."));
                }
            }
            QMetaObject::invokeMethod(this, [this] { finishScan(); }, Qt::QueuedConnection);
            releaseMemorySoon();
        },
        Qt::QueuedConnection);
}

void Library::finishScan()
{
    if (--scansPending_ > 0)
        return;
    emit scanIdle();
    backupIfDue();
}

// En el hilo del escaneo, que es el que no tiene prisa.
void Library::backupIfDue()
{
    post(scanner_, [this](Store &store) {
        Backups backups(catalogPath_);
        const QDateTime now = QDateTime::currentDateTimeUtc();
        // Si no se puede, se avisa una vez, y no cada vez que se actualiza.
        if (backupFailed_ || !backups.isDue(now))
            return;
        backupFailed_ = true;
        const QString path = backups.make(store, now, &closing_);
        backupFailed_ = false;
        if (!path.isEmpty())
            emit backupDone(path);
    });
}

void Library::loadBackups()
{
    post(slow_, [this](Store &) { emit backupsReady(Backups(catalogPath_).list()); });
}

void Library::exportTo(const QList<qint64> &workIds, const QString &path, ExportFormat format, QChar separator)
{
    post(slow_, [this, workIds, path, format, separator](Store &store) {
        if (const std::optional<int> books = exportBooks(store, workIds, path, format, separator, &closing_))
            emit exported(*books, path);
    });
}

} // namespace libros
