#include "libros/Cleanup.hpp"

#include "CatalogFile.hpp"
#include "FileContents.hpp"
#include "Folder.hpp"
#include "libros/DirectoryWalker.hpp"
#include "libros/Errors.hpp"
#include "libros/Hash.hpp"
#include "libros/Scanner.hpp"
#include "libros/WatchedFile.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <iterator>
#include <memory>
#include <tuple>
#include <utility>

namespace libros {

namespace {

constexpr qsizetype longestName = 255; // en octetos
constexpr int writeAttempts = 4; // de diez segundos cada uno, si otro está escribiendo

bool isSet(const std::atomic<bool> *flag) { return flag && flag->load(std::memory_order_relaxed); }

bool sameContents(const RepeatedFile &a, const RepeatedFile &b)
{
    return a.hash && a.hash == b.hash && a.size == b.size;
}

// Los que se pueden comparar entre sí. Si hay varios idiomas, o varios números de la serie, cada uno por su lado; y
// el que no dice el suyo no se sabe de cuáles es.
QList<QList<qsizetype>> comparable(const QList<RepeatedFile> &files)
{
    QSet<QString> languages;
    QSet<double> positions;
    for (const RepeatedFile &file : files) {
        if (!file.language.isEmpty())
            languages << file.language;
        if (file.position)
            positions << *file.position;
    }
    QHash<std::pair<QString, double>, QList<qsizetype>> parts;
    for (qsizetype i = 0; i < files.size(); ++i) {
        const RepeatedFile &file = files[i];
        if ((languages.size() > 1 && file.language.isEmpty()) || (positions.size() > 1 && !file.position))
            continue;
        parts[{ languages.size() > 1 ? file.language : QString(), positions.size() > 1 ? *file.position : 0.0 }].append(
            i);
    }
    return parts.values();
}

// Que no escanee nadie mientras tanto: daría por desaparecido, o por nuevo, lo que se está moviendo.
std::unique_ptr<QLockFile> holdScans(const Store &store)
{
    auto lock = std::make_unique<QLockFile>(store.scanLockPath());
    if (!acquireLock(*lock, 3000) && lock->error() == QLockFile::LockFailedError)
        throw Error(QCoreApplication::translate(
                        "Store", "El programa está ocupado con los libros. Inténtalo dentro de un momento."),
            lock->fileName(), Error::Kind::Busy);
    return lock;
}

FileStamp stampOf(const KnownFile &file) { return { file.size, file.mtimeMs, file.quickHash }; }

// ¿Es ese el fichero que se quitó, o es otro que se llama igual?
bool isThatFile(const QString &path, qint64 size, const std::optional<quint64> &hash)
{
    WatchedFile file(path);
    if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly) || file.size() != size)
        return false;
    return size == 0 || !hash || (quickHash(file) == hash && !file.failed);
}

// Sin el disco no se puede saber nada de sus ficheros: ni darlos por perdidos, ni por cambiados.
void requireFolder(Store &store, qint64 collectionId, const QString &root)
{
    const auto isEmpty = [&] {
        const FolderListing listing = listFolder(root, [](const QString &) { return false; });
        return listing.complete && listing.seen == 0;
    };
    if (presenceOf(root) != Presence::Present || (isEmpty() && store.hasFiles(collectionId)))
        throw Error(QCoreApplication::translate("Store",
                        "La carpeta de esos libros no está accesible ahora. Si está en otro disco, conéctalo e inténtalo "
                        "otra vez."),
            root);
}

// Como se catalogó. Los enlaces, no: quitar aquello a lo que llevan no es quitar una copia.
bool isAsKnown(const QString &path, const KnownFile &known)
{
    const QFileInfo info(path);
    return info.isFile() && !info.isSymLink() && info.size() == known.size
        && info.lastModified().toMSecsSinceEpoch() == known.mtimeMs;
}

// Además, se abre y se lee. No basta con preguntar si está: en una red, la respuesta puede ser la de hace un rato.
bool isSound(const QString &path, const KnownFile &known)
{
    if (!isAsKnown(path, known) || !known.quickHash)
        return false;
    WatchedFile file(path);
    return file.open(QIODevice::ReadOnly) && quickHash(file) == known.quickHash && !file.failed;
}

// Vacío del todo: no hay nada que perder, aunque el catálogo recuerde lo que había antes.
bool isBlank(const QString &path)
{
    const QFileInfo info(path);
    return info.isFile() && !info.isSymLink() && info.size() == 0;
}

// Los demás volúmenes de un comprimido, o las imágenes de una página web guardada: sin él no sirven para nada, y él
// solo no es el libro entero.
bool hasCompanions(const QString &path, const QString &format)
{
    static const QRegularExpression volume(QStringLiteral("^(.*\\.part)\\d{1,6}\\.(rar|exe)$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QString name = path.section(QLatin1Char('/'), -1);
    if (const auto own = volume.match(name); own.hasMatch()) {
        const FolderListing volumes = listFolder(path.section(QLatin1Char('/'), 0, -2), [&](const QString &other) {
            const auto match = volume.match(other);
            return other != name && match.hasMatch()
                && match.captured(1).compare(own.captured(1), Qt::CaseInsensitive) == 0;
        });
        if (!volumes.complete || !volumes.entries.empty())
            return true;
    }
    const qsizetype dot = path.lastIndexOf(QLatin1Char('.'));
    const QString stem = dot > path.lastIndexOf(QLatin1Char('/')) ? path.left(dot) : path;
    QStringList others;
    // Los navegadores le ponen el nombre en su idioma.
    if (format == QLatin1String("html"))
        for (const char *suffix : { "_files", ".files", "_archivos", "_fichiers", "-Dateien", "_file", "_arquivos",
                 "_ficheiros", "_fitxers", "_fitxategiak", "_bestanden", "-filer", "_pliki" })
            others << stem + QLatin1String(suffix);
    else if (format == QLatin1String("rar") || format == QLatin1String("cbr"))
        others << stem + QStringLiteral(".r00") << stem + QStringLiteral(".r01") << stem + QStringLiteral(".R00")
               << stem + QStringLiteral(".R01");
    else if (format == QLatin1String("zip") || format == QLatin1String("cbz"))
        others << stem + QStringLiteral(".z01") << stem + QStringLiteral(".Z01");
    else if (format == QLatin1String("ace"))
        others << stem + QStringLiteral(".c00") << stem + QStringLiteral(".C00");
    // No poder mirar no es que no estén.
    return std::any_of(
        others.cbegin(), others.cend(), [](const QString &other) { return presenceOf(other) != Presence::Missing; });
}

// Quita ficheros de uno en uno.
class Remover {
public:
    Remover(Store &store, Trash &trash, const ReaderRegistry &readers, const QList<Discard> &discards,
        const std::atomic<bool> *cancel)
        : store_(store)
        , trash_(trash)
        , readers_(readers)
        , cancel_(cancel)
    {
        for (const Discard &discard : discards)
            going_ << discard.file;
        const QList<Collection> collections = store.collections();
        for (const Collection &collection : collections)
            roots_.insert(collection.id, collection.root);
    }

    // Por qué no se ha quitado; nada, si se ha quitado, y entonces `trashed` dice dónde está.
    std::optional<KeptFile::Reason> remove(const Discard &discard, QString &name, QString &trashed) const
    {
        using Reason = KeptFile::Reason;
        const std::optional<KnownFile> file = store_.knownFile(discard.file);
        if (!file)
            return Reason::Changed;
        const QString path = pathOf(*file);
        name = file->path.section(QLatin1Char('/'), -1);
        // Un escaneo posterior a la lista puede haber puesto otro libro en su sitio, con el mismo número.
        if (stampOf(*file) != discard.seen)
            return Reason::Changed;
        if (discard.reason == DiscardReason::Faulty) {
            if (const std::optional<Reason> doubt = doubtAbout(*file, path, discard.issue))
                return doubt;
            return take(path, *file, discard.permanent, [] { return true; }, trashed);
        }
        const std::optional<KnownFile> keeper = store_.knownFile(discard.keeper);
        if (!isPresent(*file) || !isAsKnown(path, *file))
            return Reason::Changed;
        // Uno protegido, por ejemplo, está, pero no vale por el otro.
        if (!keeper || going_.contains(discard.keeper) || !isPresent(*keeper) || stampOf(*keeper) != discard.keeperSeen
            || store_.fileIssue(keeper->id))
            return Reason::KeeperChanged;
        const QString keeperPath = pathOf(*keeper);
        if (!isSound(keeperPath, *keeper))
            return Reason::KeeperChanged;
        // La misma carpeta puede verse por dos sitios: quitar uno sería quitar los dos.
        const FolderIdentity identity = folderIdentity(path);
        if (identity != FolderIdentity() && identity == folderIdentity(keeperPath))
            return Reason::SameFile;
        if (discard.reason == DiscardReason::Identical && !haveSameContents(path, keeperPath, cancel_))
            return Reason::Different;
        return take(path, *file, discard.permanent, [&] { return isSound(keeperPath, *keeper); }, trashed);
    }

private:
    // Con algún problema: no hay otro que se quede en su lugar, así que tiene que seguir siendo el que el usuario vio en
    // la lista, y pasarle lo mismo al volver a leerlo.
    std::optional<KeptFile::Reason> doubtAbout(
        const KnownFile &file, const QString &path, std::optional<IssueType> issue) const
    {
        using Reason = KeptFile::Reason;
        if (file.state == QLatin1String("desaparecido") || !file.accessible)
            return Reason::Changed;
        if (!(issue == IssueType::Empty && isBlank(path)) && !isSound(path, file))
            return Reason::Changed;
        if (!issue || !isBookFault(*issue) || store_.fileIssue(file.id) != issue
            || currentIssue(roots_.value(file.collectionId), file.path, readers_) != issue)
            return Reason::Recovered;
        return std::nullopt;
    }

    // `intact` dice si el que se queda sigue en su sitio.
    std::optional<KeptFile::Reason> take(const QString &path, const KnownFile &file, bool permanent,
        const std::function<bool()> &intact, QString &trashed) const
    {
        using Reason = KeptFile::Reason;
        if (hasCompanions(path, file.format))
            return Reason::Companions;
        if (!trash_.isAvailable(path))
            return permanent ? erase(path, intact) : Reason::NoTrash;
        const std::optional<QString> where = trash_.move(path);
        if (!where)
            return Reason::Failed;
        // Si con él se ha ido también el que se quedaba, eran el mismo aunque el sistema no lo dijera.
        if (!where->isEmpty() && !intact() && trash_.restore(*where, path))
            return Reason::KeeperChanged;
        trashed = *where;
        return std::nullopt;
    }

    static bool isPresent(const KnownFile &file) { return file.state == QLatin1String("presente") && file.accessible; }

    QString pathOf(const KnownFile &file) const
    {
        return roots_.value(file.collectionId) + QLatin1Char('/') + file.path;
    }

    // Sin vuelta atrás: primero se le cambia el nombre, que sí la tiene, para ver que el otro sigue en su sitio.
    static std::optional<KeptFile::Reason> erase(const QString &path, const std::function<bool()> &intact)
    {
        QString aside = path + QStringLiteral(".quitar");
        if (QFile::encodeName(aside.section(QLatin1Char('/'), -1)).size() > longestName)
            aside = path.section(QLatin1Char('/'), 0, -2) + QStringLiteral("/libro.quitar");
        if (!QFile::rename(path, aside))
            return KeptFile::Reason::Failed;
        const bool sound = intact();
        if (sound && QFile::remove(aside))
            return std::nullopt;
        QFile::rename(aside, path);
        return sound ? KeptFile::Reason::Failed : KeptFile::Reason::KeeperChanged;
    }

    Store &store_;
    Trash &trash_;
    const ReaderRegistry &readers_;
    const std::atomic<bool> *cancel_;
    QSet<qint64> going_;
    QHash<qint64, QString> roots_;
};

// Dónde está cada fichero, y si hay papelera. Dentro de una colección puede haber una carpeta que es de otro disco. Se
// pregunta una vez por cada disco: en una red puede tardar.
class Places {
public:
    Places(Store &store, Trash &trash)
        : trash_(trash)
    {
        const QList<Collection> collections = store.collections();
        for (const Collection &collection : collections)
            collections_.insert(collection.id, collection);
    }

    QString path(qint64 collection, const QString &relative) const
    {
        return collections_.value(collection).root + QLatin1Char('/') + relative;
    }
    // `shown` empieza por el nombre de la colección.
    QString shownPath(qint64 collection, const QString &shown) const
    {
        return path(collection, shown.mid(collections_.value(collection).name.size() + 1));
    }

    bool hasTrash(qint64 collection, const QString &path)
    {
        if (!collections_.value(collection).available)
            return false;
        const QString folder = path.section(QLatin1Char('/'), 0, -2);
        const auto known = byFolder_.constFind(folder);
        if (known != byFolder_.constEnd())
            return *known;
        const FolderIdentity identity = folderIdentity(folder);
        const auto sameDisk = byDisk_.constFind(identity.device);
        const bool available
            = identity != FolderIdentity() && sameDisk != byDisk_.constEnd() ? *sameDisk : trash_.isAvailable(folder);
        if (identity != FolderIdentity())
            byDisk_.insert(identity.device, available);
        byFolder_.insert(folder, available);
        return available;
    }

private:
    Trash &trash_;
    QHash<qint64, Collection> collections_;
    QHash<QString, bool> byFolder_;
    QHash<quint64, bool> byDisk_;
};

} // namespace

QList<Issue> listIssues(Store &store, Trash &trash)
{
    QList<Issue> issues = store.issues();
    Places places(store, trash);
    for (Issue &issue : issues)
        issue.recoverable = places.hasTrash(issue.collectionId, places.path(issue.collectionId, issue.path));
    return issues;
}

QList<RepeatedBook> repeatedBooks(Store &store, Trash &trash, const QList<QList<qint64>> &groups)
{
    QList<RepeatedBook> books = store.repeatedBooks(groups);
    Places places(store, trash);
    for (RepeatedBook &book : books) {
        // Un enlace no es una copia: ni sobra, ni vale para quedarse en lugar de otra. Y sin el fichero al que lleva no
        // serviría de nada: ese tampoco se toca.
        QSet<QString> linked;
        for (const RepeatedFile &file : std::as_const(book.files)) {
            if (const QFileInfo info(places.shownPath(file.collection, file.path)); info.isSymLink())
                linked << info.canonicalFilePath() << info.absoluteFilePath();
        }
        if (!linked.isEmpty()) {
            book.files.removeIf([&](const RepeatedFile &file) {
                const QFileInfo info(places.shownPath(file.collection, file.path));
                return linked.contains(info.absoluteFilePath()) || linked.contains(info.canonicalFilePath());
            });
        }
        for (RepeatedFile &file : book.files)
            file.recoverable = places.hasTrash(file.collection, places.shownPath(file.collection, file.path));
    }
    books.removeIf([](const RepeatedBook &book) { return book.files.size() < 2; });
    return books;
}

QList<Discard> planCleanup(const RepeatedBook &book, const CleanupRules &rules)
{
    const QList<RepeatedFile> &files = book.files;
    // Por cuál se quita cada uno; -1, si se queda. El otro puede quitarse después por un tercero.
    QList<qsizetype> keeperOf(files.size(), -1);
    const auto stays = [&](qsizetype i) { return keeperOf[i] < 0; };
    const auto removable = [&](qsizetype i) { return rules.external || !files[i].external; };
    // Cuanto menor, mejor.
    const auto rank = [&](qsizetype i) {
        const qint64 cover = files[i].cover ? 0 : 1;
        const qint64 size = -files[i].size;
        // El convertido, el último: la portada se la ha podido inventar Calibre.
        return rules.sameFormat == KeepFirst::Largest ? std::tuple(files[i].converted, size, cover)
                                                      : std::tuple(files[i].converted, cover, size);
    };
    const auto best = [&](const QList<qsizetype> &list) {
        return *std::min_element(
            list.cbegin(), list.cend(), [&](qsizetype a, qsizetype b) { return rank(a) < rank(b); });
    };

    const QList<QList<qsizetype>> parts = comparable(files);
    for (const QList<qsizetype> &part : parts) {
        QList<qsizetype> others;
        std::copy_if(part.cbegin(), part.cend(), std::back_inserter(others),
            [&](qsizetype i) { return !rules.formats.contains(files[i].format); });
        if (!others.isEmpty()) {
            const qsizetype keeper = best(others);
            for (const qsizetype i : part) {
                if (rules.formats.contains(files[i].format) && removable(i))
                    keeperOf[i] = keeper;
            }
        }
        if (!rules.sameFormat)
            continue;
        QHash<QString, QList<qsizetype>> byFormat;
        for (const qsizetype i : part) {
            if (stays(i))
                byFormat[files[i].format].append(i);
        }
        for (const QList<qsizetype> &same : std::as_const(byFormat)) {
            const qsizetype keeper = best(same);
            // Los que empatan en todo se quedan: la regla no dice cuál sobra.
            for (const qsizetype i : same) {
                if (rank(keeper) < rank(i) && removable(i))
                    keeperOf[i] = keeper;
            }
        }
    }
    if (rules.identical) {
        QHash<std::pair<quint64, qint64>, qsizetype> kept;
        // Cualquiera vale. Antes el que no se puede quitar, y luego aquel del que salen los datos del libro.
        QList<qsizetype> order;
        for (qsizetype i = 0; i < files.size(); ++i) {
            if (stays(i) && files[i].hash)
                order.append(i);
        }
        std::stable_sort(order.begin(), order.end(), [&](qsizetype a, qsizetype b) {
            return std::tuple(removable(a), !files[a].external, files[a].converted, !files[a].principal)
                < std::tuple(removable(b), !files[b].external, files[b].converted, !files[b].principal);
        });
        for (const qsizetype i : std::as_const(order)) {
            const std::pair<quint64, qint64> contents { *files[i].hash, files[i].size };
            if (const auto it = kept.constFind(contents); it == kept.constEnd())
                kept.insert(contents, i);
            else if (removable(i))
                keeperOf[i] = *it;
        }
    }

    QList<Discard> discards;
    for (qsizetype i = 0; i < files.size(); ++i) {
        if (stays(i))
            continue;
        qsizetype keeper = keeperOf[i];
        while (!stays(keeper))
            keeper = keeperOf[keeper];
        const DiscardReason reason = sameContents(files[i], files[keeper]) ? DiscardReason::Identical
            : files[i].format == files[keeper].format                      ? DiscardReason::SameFormat
                                                                           : DiscardReason::OtherFormat;
        discards.append({ files[i].id, files[keeper].id, reason, !files[i].recoverable, std::nullopt, files[i].stamp,
            files[keeper].stamp });
    }
    return discards;
}

CleanupSummary cleanUp(Store &store, Trash &trash, const ReaderRegistry &readers, const QList<Discard> &discards,
    const std::atomic<bool> *cancel, const std::function<void(const CleanupProgress &)> &progress, qint64 redo)
{
    const std::unique_ptr<QLockFile> lock = holdScans(store);
    if (redo) {
        QHash<qint64, QString> roots;
        for (const Discard &discard : discards) {
            if (const std::optional<KnownFile> file = store.knownFile(discard.file); file && !roots.contains(file->collectionId)) {
                if (const std::optional<Collection> collection = store.collection(file->collectionId))
                    roots.insert(collection->id, collection->root);
            }
        }
        for (auto it = roots.cbegin(); it != roots.cend(); ++it)
            requireFolder(store, it.key(), it.value());
    }
    finishInterruptedCleanup(store);
    const Remover remover(store, trash, readers, discards, cancel);
    CleanupSummary summary;
    CleanupProgress state;
    state.total = int(discards.size());
    QElapsedTimer sinceReport;
    QList<Discarded> done;
    for (const Discard &discard : discards) {
        if (isSet(cancel)) {
            summary.stop = CleanupSummary::Stop::Cancelled;
            break;
        }
        QString name, trashed;
        std::optional<KeptFile::Reason> kept;
        try {
            kept = remover.remove(discard, name, trashed);
        } catch (const Error &e) {
            // Falla el catálogo. Lo que ya se ha quitado hay que apuntarlo igual.
            summary.stop = CleanupSummary::Stop::Failed;
            summary.message = e.message();
            break;
        }
        ++state.done;
        state.name = name;
        // Miles de avisos por segundo no sirven de nada.
        if (progress && (!sinceReport.isValid() || sinceReport.elapsed() >= 50)) {
            progress(state);
            sinceReport.start();
        }
        if (kept) {
            // Parado a media comparación: no es que fueran distintos.
            if (!isSet(cancel))
                summary.kept.append({ name, *kept });
            continue;
        }
        done.append({ discard, trashed });
        try {
            store.addPending(done.last());
        } catch (const Error &) {
            // Es por si el programa muere a mitad; si no, se apunta todo al final.
        }
        ++(discard.permanent && trashed.isEmpty() ? summary.deleted : summary.trashed);
        if (trashed.isEmpty() && !discard.permanent) {
            summary.stop = CleanupSummary::Stop::Unknown;
            break;
        }
    }

    for (int attempt = 1;; ++attempt) {
        try {
            // Mientras se quitaban, el usuario puede haber corregido un libro: entonces ya no es rehacer, sino algo nuevo.
            if (!redo || !store.redo(redo, done))
                store.discardFiles(done);
            return summary;
        } catch (const Error &e) {
            if (e.kind() == Error::Kind::Busy && attempt < writeAttempts)
                continue;
            // Si no se puede apuntar, no se podría deshacer: cada uno a su sitio. Los que se han borrado del todo no
            // vuelven, y hay que decirlo.
            summary.stop = CleanupSummary::Stop::Failed;
            summary.message = e.message();
            for (const Discarded &discarded : std::as_const(done)) {
                if (discarded.trashed.isEmpty())
                    continue;
                try {
                    const std::optional<FileLocation> location = store.fileLocation(discarded.discard.file);
                    if (location && trash.restore(discarded.trashed, location->path))
                        --summary.trashed;
                } catch (const Error &) {
                    // Sigue en la papelera, y así se dice.
                }
            }
            return summary;
        }
    }
}

std::optional<Change> undoCleanup(Store &store, Trash &trash, qint64 changeId, int &lost)
{
    const std::unique_ptr<QLockFile> lock = holdScans(store);
    lost = 0;
    const QList<DiscardedFile> files = store.discardedIn(changeId);
    QSet<QString> checked;
    for (const DiscardedFile &file : files) {
        if (checked.contains(file.root))
            continue;
        checked << file.root;
        const std::optional<KnownFile> known = store.knownFile(file.file);
        requireFolder(store, known ? known->collectionId : 0, file.root);
    }
    const auto bringBack = [&](const DiscardedFile &file) {
        // En la papelera puede haber ahora otra cosa con ese nombre.
        const QStringList places = file.trashed.isEmpty()
            ? QStringList()
            : QStringList { file.trashed, QDir::cleanPath(QDir(file.root).filePath(file.trashedFromRoot)) };
        const auto place = std::find_if(places.cbegin(), places.cend(),
            [&](const QString &path) { return isThatFile(path, file.size, file.quickHash); });
        // Puede haberlo devuelto ya el usuario, desde la papelera.
        if (place == places.cend())
            return isThatFile(file.path, file.size, file.quickHash);
        // Su carpeta se quedaría vacía, y el usuario puede haberla quitado.
        QDir().mkpath(QFileInfo(file.path).path());
        return trash.restore(*place, file.path);
    };
    return store.undoDiscard(changeId, [&] {
        QSet<qint64> back;
        for (const DiscardedFile &file : files) {
            if (bringBack(file))
                back << file.file;
        }
        lost = int(files.size() - back.size());
        return back;
    });
}

int finishInterruptedCleanup(Store &store)
{
    const QList<Discarded> pending = store.pendingDiscards();
    QList<Discarded> gone;
    QList<qint64> stale;
    for (const Discarded &discarded : pending) {
        const std::optional<KnownFile> file = store.knownFile(discarded.discard.file);
        const std::optional<Collection> collection = file ? store.collection(file->collectionId) : std::nullopt;
        if (!collection) {
            stale << discarded.discard.file;
            continue;
        }
        if (presenceOf(collection->root) != Presence::Present)
            continue; // cuando esté el disco
        if (presenceOf(collection->root + QLatin1Char('/') + file->path) == Presence::Missing)
            gone.append(discarded);
        else
            stale << discarded.discard.file; // se devolvió
    }
    store.forgetPending(stale);
    return gone.isEmpty() ? 0 : store.discardFiles(gone);
}

} // namespace libros
