#include "libros/Cleanup.hpp"

#include "CatalogFile.hpp"
#include "Folder.hpp"
#include "libros/DirectoryWalker.hpp"
#include "libros/Errors.hpp"
#include "libros/Hash.hpp"
#include "libros/Scanner.hpp"
#include "libros/WatchedFile.hpp"

#include <QCoreApplication>
#include <QDateTime>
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

// Enteros, y no por la huella: el siguiente paso no siempre tiene vuelta atrás.
bool areIdentical(const QString &a, const QString &b, const std::atomic<bool> *cancel)
{
    WatchedFile first(a);
    WatchedFile second(b);
    if (!first.open(QIODevice::ReadOnly) || !second.open(QIODevice::ReadOnly) || first.size() != second.size())
        return false;
    constexpr qint64 block = 1 << 20;
    for (qint64 left = first.size(); left > 0;) {
        if (isSet(cancel))
            return false;
        const QByteArray one = first.read(std::min(block, left));
        if (one.isEmpty() || one != second.read(one.size()) || first.failed || second.failed)
            return false;
        left -= one.size();
    }
    return true;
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
    if (format == QLatin1String("html"))
        others << stem + QStringLiteral("_files") << stem + QStringLiteral("_archivos")
               << stem + QStringLiteral("_fichiers") << stem + QStringLiteral("-Dateien");
    else if (format == QLatin1String("rar") || format == QLatin1String("cbr"))
        others << stem + QStringLiteral(".r00") << stem + QStringLiteral(".r01");
    else if (format == QLatin1String("zip") || format == QLatin1String("cbz"))
        others << stem + QStringLiteral(".z01");
    else if (format == QLatin1String("ace"))
        others << stem + QStringLiteral(".c00");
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
        if (discard.reason == DiscardReason::Faulty) {
            if (const std::optional<Reason> doubt = doubtAbout(*file, path, discard.issue))
                return doubt;
            return take(path, *file, discard.permanent, [] { return true; }, trashed);
        }
        const std::optional<KnownFile> keeper = store_.knownFile(discard.keeper);
        if (!isPresent(*file) || !isAsKnown(path, *file))
            return Reason::Changed;
        if (!keeper || going_.contains(discard.keeper) || !isPresent(*keeper))
            return Reason::KeeperChanged;
        const QString keeperPath = pathOf(*keeper);
        if (!isSound(keeperPath, *keeper))
            return Reason::KeeperChanged;
        // La misma carpeta puede verse por dos sitios: quitar uno sería quitar los dos.
        const FolderIdentity identity = folderIdentity(path);
        if (identity != FolderIdentity() && identity == folderIdentity(keeperPath))
            return Reason::SameFile;
        if (discard.reason == DiscardReason::Identical && !areIdentical(path, keeperPath, cancel_))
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
        const QString aside = path + QStringLiteral(".quitar");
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

// En qué colecciones hay papelera. Se pregunta una vez por cada una: en una red puede tardar.
QHash<qint64, bool> collectionsWithTrash(Store &store, Trash &trash)
{
    QHash<qint64, bool> available;
    const QList<Collection> collections = store.collections();
    for (const Collection &collection : collections)
        available.insert(collection.id, collection.available && trash.isAvailable(collection.root));
    return available;
}

} // namespace

QList<Issue> listIssues(Store &store, Trash &trash)
{
    QList<Issue> issues = store.issues();
    const QHash<qint64, bool> available = collectionsWithTrash(store, trash);
    for (Issue &issue : issues)
        issue.recoverable = available.value(issue.collectionId);
    return issues;
}

QList<RepeatedBook> repeatedBooks(Store &store, Trash &trash, const QList<QList<qint64>> &groups)
{
    QList<RepeatedBook> books = store.repeatedBooks(groups);
    const QHash<qint64, bool> available = collectionsWithTrash(store, trash);
    for (RepeatedBook &book : books) {
        for (RepeatedFile &file : book.files)
            file.recoverable = available.value(file.collection);
    }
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
        return rules.sameFormat == KeepFirst::Largest ? std::pair(size, cover) : std::pair(cover, size);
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
            return std::tuple(removable(a), !files[a].external, !files[a].principal)
                < std::tuple(removable(b), !files[b].external, !files[b].principal);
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
        discards.append({ files[i].id, files[keeper].id, reason, !files[i].recoverable });
    }
    return discards;
}

CleanupSummary cleanUp(Store &store, Trash &trash, const ReaderRegistry &readers, const QList<Discard> &discards,
    const std::atomic<bool> *cancel, const std::function<void(const CleanupProgress &)> &progress, qint64 redo)
{
    const std::unique_ptr<QLockFile> lock = holdScans(store);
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
        const std::optional<KeptFile::Reason> kept = remover.remove(discard, name, trashed);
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
        ++(discard.permanent && trashed.isEmpty() ? summary.deleted : summary.trashed);
        if (trashed.isEmpty() && !discard.permanent) {
            summary.stop = CleanupSummary::Stop::Unknown;
            break;
        }
    }

    for (int attempt = 1;; ++attempt) {
        try {
            if (redo)
                store.redo(redo, done);
            else
                store.discardFiles(done);
            return summary;
        } catch (const Error &e) {
            if (e.kind() == Error::Kind::Busy && attempt < writeAttempts)
                continue;
            // Si no se puede apuntar, no se podría deshacer: cada uno a su sitio.
            for (const Discarded &discarded : std::as_const(done)) {
                if (const std::optional<FileLocation> location = store.fileLocation(discarded.discard.file))
                    trash.restore(discarded.trashed, location->path);
            }
            throw;
        }
    }
}

std::optional<Change> undoCleanup(Store &store, Trash &trash, qint64 changeId, int &lost)
{
    const std::unique_ptr<QLockFile> lock = holdScans(store);
    lost = 0;
    QSet<qint64> back;
    const QList<DiscardedFile> files = store.discardedIn(changeId);
    for (const DiscardedFile &file : files) {
        // Puede haberlo devuelto ya el usuario, desde la papelera.
        const bool inTrash = !file.trashed.isEmpty() && presenceOf(file.trashed) == Presence::Present;
        if (inTrash ? trash.restore(file.trashed, file.path) : presenceOf(file.path) == Presence::Present)
            back << file.file;
        else
            ++lost;
    }
    return store.undo(changeId, back);
}

} // namespace libros
