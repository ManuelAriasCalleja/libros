#include "libros/Convert.hpp"

#include "FileContents.hpp"
#include "Inside.hpp"
#include "libros/Devices.hpp"
#include "libros/Text.hpp"
#include "libros/WatchedFile.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QStorageInfo>
#include <QTemporaryDir>

#include <algorithm>

namespace libros {

namespace {

const QString epub = QStringLiteral("epub");
const QString lockName = QStringLiteral("en-uso");

struct Item {
    qint64 workId = 0;
    QString title;
    QString authors;
    QString authorSort;
    QString source;
    QString format;
    QString target;
    qint64 size = 0;
};

bool isSet(const std::atomic<bool> *flag) { return flag && flag->load(std::memory_order_relaxed); }

// La carpeta sin enlaces; puede no existir, pero aquella en la que está, sí. Vacía si no puede ser.
QString realFolder(const QString &folder)
{
    if (folder.isEmpty() || !QDir::isAbsolutePath(folder))
        return {};
    const QFileInfo info(QDir::cleanPath(folder));
    if (info.exists())
        return info.isDir() ? info.canonicalFilePath() : QString();
    const QString parent = QFileInfo(info.absolutePath()).canonicalFilePath();
    // Un enlace que no lleva a ningún sitio no existe, y tampoco se puede crear ahí una carpeta.
    if (parent.isEmpty() || info.isSymLink())
        return {};
    return QDir(parent).filePath(info.fileName());
}

// La colección tiene libros y su carpeta no está, y donde debería estar no hay nada: es el sitio en el que se monta un
// disco que ahora no está. Guardar ahí haría que el escaneo diera por borrados los que tiene (E-9).
bool isUnmounted(Store &store, const Collection &collection)
{
    if (QFileInfo::exists(collection.root))
        return false;
    const QDir parent(QFileInfo(collection.root).absolutePath());
    return parent.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot)
        && store.hasFiles(collection.id);
}

// Lo que dejó a medias el programa si murió de golpe. Solo lo suyo, y si no lo está usando nadie.
void clearAbandoned(const QString &folder)
{
    static const QRegularExpression own(QStringLiteral("^\\.libros-[A-Za-z0-9]{6}$"));
    const QFileInfoList found = QDir(folder).entryInfoList(
        { QStringLiteral(".libros-*") }, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo &info : found) {
        QDir work(info.filePath());
        if (!own.match(info.fileName()).hasMatch() || !work.exists(lockName))
            continue;
        QLockFile lock(work.filePath(lockName));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0))
            continue;
        lock.unlock();
        work.removeRecursively();
    }
}

// Los nombres de los EPUB que hay en la carpeta y los que son de otro libro, para darle a cada uno el suyo.
class Names {
public:
    Names(Store &store, const QString &folder)
        : store_(store)
        , folder_(folder)
    {
        const QStringList files = QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System);
        for (const QString &file : files)
            present_.insert(pathKey(file), file);
        const QStringList known = store.conversions(folder);
        owned_ = QSet<QString>(known.cbegin(), known.cend());
    }

    struct Place {
        QString file;
        bool exists = false;
        bool known = true; // si existe: está apuntado que es de este libro
    };

    Place placeFor(qint64 workId, const QString &name)
    {
        const QStringList mine = store_.conversions(folder_, workId);
        for (const QString &key : mine) {
            if (present_.contains(key) && !taken_.contains(key))
                return take(key, present_.value(key), true, true);
        }
        for (int i = 1;; ++i) {
            const QString file = i == 1 ? QStringLiteral("%1.epub").arg(name)
                                        : QStringLiteral("%1 (%2).epub").arg(name, QString::number(i));
            const QString key = pathKey(file);
            const bool own = mine.contains(key);
            if (taken_.contains(key) || (owned_.contains(key) && !own))
                continue;
            if (present_.contains(key)) {
                const QString path = QDir(folder_).filePath(present_.value(key));
                if (!QFileInfo(path).isFile() || store_.mayBelongToAnother(path, workId))
                    continue;
                return take(key, present_.value(key), true, false);
            }
            // Uno nuevo donde hubo otro entra en el catálogo como si fuera aquel.
            if (const qint64 before = own ? 0 : store_.workAt(QDir(folder_).filePath(file)); before && before != workId)
                continue;
            return take(key, file, false, true);
        }
    }

private:
    Place take(const QString &key, const QString &file, bool exists, bool known)
    {
        taken_.insert(key);
        return { QDir(folder_).filePath(file), exists, known };
    }

    Store &store_;
    QString folder_;
    QHash<QString, QString> present_;
    QSet<QString> owned_;
    QSet<QString> taken_; // en esta tanda
};

enum class CopyResult { Ok, ReadError, WriteError, Cancelled };

CopyResult copySource(const QString &from, const QString &to, const std::atomic<bool> *cancel)
{
    WatchedFile in(from);
    if (!in.open(QIODevice::ReadOnly))
        return CopyResult::ReadError;
    QFile out(to);
    if (!out.open(QIODevice::WriteOnly))
        return CopyResult::WriteError;
    const qint64 expected = in.size();
    qint64 total = 0;
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    for (;;) {
        if (isSet(cancel))
            return CopyResult::Cancelled;
        const qint64 n = in.read(buffer.data(), buffer.size());
        if (n < 0 || in.failed)
            return CopyResult::ReadError;
        if (n == 0)
            break;
        if (out.write(buffer.constData(), n) != n)
            return CopyResult::WriteError;
        total += n;
    }
    if (total != expected)
        return CopyResult::ReadError; // se ha acortado mientras se leía
    return out.flush() ? CopyResult::Ok : CopyResult::WriteError;
}

std::optional<ReadResult> readWith(const FormatReader *reader, const QString &path)
{
    QFile file(path);
    if (!reader || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    return reader->read(file);
}

enum class Outcome { Converted, Protected, Failed, ReadError, WriteError, NoSpace, NoConverter, Cancelled };

// La copia del original, lo que Calibre saca de él y el resultado.
bool hasSpaceFor(const Item &item, const QString &folder)
{
    const qint64 available = QStorageInfo(folder).bytesAvailable();
    return available < 0 || available >= item.size * 3 + 10'000'000;
}

Outcome convertOne(const Item &item, const ReaderRegistry &readers, const Converter &converter, const QString &folder,
    const std::atomic<bool> *cancel, const std::function<void(int)> &percent)
{
    // En la misma carpeta: así, al acabar, ponerlo en su sitio es solo cambiarle el nombre. Y Calibre, si es de
    // Flatpak, no ve la carpeta temporal del sistema.
    const QTemporaryDir work(QDir(folder).filePath(QStringLiteral(".libros-XXXXXX")));
    if (!work.isValid())
        return Outcome::WriteError;
    // Mientras se usa, para `clearAbandoned`. Si no se puede (un disco de red), se sigue igual.
    QLockFile inUse(work.filePath(lockName));
    inUse.setStaleLockTime(0);
    inUse.tryLock(0);
    // Con la extensión de su formato, que es por lo que se guía Calibre, y la del original puede estar mal.
    const QString source = work.filePath(QStringLiteral("libro.") + item.format);
    switch (copySource(item.source, source, cancel)) {
    case CopyResult::Ok:
        break;
    case CopyResult::ReadError:
        return Outcome::ReadError;
    case CopyResult::WriteError:
        // Aquí, y no después: al volver se borra lo copiado, y parecería que hay sitio.
        return hasSpaceFor(item, folder) ? Outcome::WriteError : Outcome::NoSpace;
    case CopyResult::Cancelled:
        return Outcome::Cancelled;
    }
    try {
        const std::optional<ReadResult> original = readWith(readers.byFormat(item.format), source);
        if (original && original->issue == IssueType::Protected)
            return Outcome::Protected;
    } catch (const std::exception &) {
        return Outcome::ReadError; // un fichero estropeado no detiene la tanda
    }

    const QString made = work.filePath(QStringLiteral("convertido.epub"));
    switch (runConverter(
        converter, { source, made, work.path(), item.title, item.authors, item.authorSort }, cancel, percent)) {
    case ConversionResult::Ok:
        break;
    case ConversionResult::Failed:
        return hasSpaceFor(item, folder) ? Outcome::Failed : Outcome::NoSpace;
    case ConversionResult::NoSpace:
        return Outcome::NoSpace;
    case ConversionResult::Protected:
        return Outcome::Protected;
    case ConversionResult::NotStarted:
        return Outcome::NoConverter;
    case ConversionResult::Cancelled:
        return Outcome::Cancelled;
    }
    // Que diga que ha ido bien no basta: tiene que ser un epub que se pueda leer.
    try {
        const std::optional<ReadResult> result = readWith(readers.byFormat(epub), made);
        if (!result || !result->readable || result->issue)
            return Outcome::Failed;
    } catch (const std::exception &) {
        return Outcome::Failed;
    }
    // Calibre no espera a que llegue al disco: si se va la luz, quedaría un epub vacío que parece bueno.
    if (QFile written(made); !written.open(QIODevice::ReadWrite) || !syncToDisk(written))
        return Outcome::WriteError;
    // No sustituye al que haya: si ha aparecido otro con ese nombre mientras tanto, falla.
    return QFile::rename(made, item.target) ? Outcome::Converted : Outcome::WriteError;
}

} // namespace

QStringList convertibleFormats()
{
    // Los html no están: sin las imágenes que tienen al lado no son el mismo libro. Calibre no lee los doc.
    return { QStringLiteral("azw3"), QStringLiteral("mobi"), QStringLiteral("fb2"), QStringLiteral("docx"),
        QStringLiteral("odt"), QStringLiteral("lit"), QStringLiteral("lrf"), QStringLiteral("rtf"),
        QStringLiteral("pdb"), QStringLiteral("chm"), QStringLiteral("txt"), QStringLiteral("cbz"),
        QStringLiteral("cbr"), QStringLiteral("cb7"), QStringLiteral("djvu"), QStringLiteral("pdf") };
}

ConversionPlace conversionPlace(Store &store, const QStringList &candidates, const QString &name)
{
    ConversionPlace rejected;
    for (const QString &candidate : candidates) {
        if (candidate.isEmpty())
            continue;
        const QString clean = QDir::cleanPath(candidate);
        const bool own = pathKey(QFileInfo(clean).fileName()) == pathKey(name);
        const QStringList tries = own ? QStringList { clean } : QStringList { clean, QDir(clean).filePath(name) };
        for (const QString &folder : tries) {
            const QString real = realFolder(folder);
            if (real.isEmpty())
                continue;
            const std::optional<Collection> collection = collectionAt(store, real);
            if (collection && collection->converted && isUnmounted(store, *collection))
                continue;
            const QFileInfo info(collection && collection->converted ? collection->root : real);
            if (!QFileInfo(info.exists() ? info.filePath() : info.absolutePath()).isWritable())
                continue;
            if (collection && collection->converted)
                return { collection->root, {} };
            if (collection) {
                if (rejected.collection.isEmpty())
                    rejected.collection = collection->name;
            } else if (folder == tries.last() && store.isFreeRoot(real)) {
                return { folder, {} };
            }
        }
    }
    return rejected;
}

ConversionSummary convertToEpub(Store &store, const ReaderRegistry &readers, const ConverterFinder &find,
    const QString &folder, const QList<qint64> &workIds, const std::atomic<bool> *cancel,
    const std::function<void(const ConversionProgress &)> &progress, std::atomic<int> *waitingWrites)
{
    using Stop = ConversionSummary::Stop;
    using Reason = UnconvertedBook::Reason;
    ConversionSummary summary;
    const auto stop = [&](Stop reason) {
        summary.stop = reason;
        return summary;
    };

    const std::optional<Converter> converter = find();
    if (!converter)
        return stop(Stop::NoConverter);
    const QString real = realFolder(folder);
    if (real.isEmpty())
        return stop(Stop::NotWritable);
    if (const std::optional<Collection> collection = collectionAt(store, real)) {
        if (!collection->converted) {
            summary.collection = collection->name;
            return stop(Stop::InsideCollection);
        }
        if (isUnmounted(store, *collection))
            return stop(Stop::NotWritable);
    } else if (!store.isFreeRoot(real)) {
        return stop(Stop::NotWritable); // no podría ser una colección, y no saldrían en el catálogo
    }

    clearAbandoned(real);
    const QStringList formats = convertibleFormats();
    QList<Item> items;
    Names names(store, real);
    for (const qint64 id : workIds) {
        if (isSet(cancel))
            return stop(Stop::Cancelled);
        const QList<SearchRow> rows = store.rows({ id });
        if (rows.isEmpty())
            continue; // se ha quitado del catálogo mientras tanto
        const SearchRow &book = rows.first();
        const QList<WorkFile> all = store.workFiles(id);
        QList<WorkFile> usable;
        QStringList present;
        bool good = false; // está en un epub que se lee bien, y se puede abrir ahora
        for (const WorkFile &file : all) {
            good = good || (file.format == epub && file.readable && QFileInfo(file.path).isFile());
            if (formats.contains(file.format))
                usable << file;
            if (!present.contains(file.format))
                present << file.format;
        }
        if (good || (usable.isEmpty() && present.contains(epub))) {
            ++summary.alreadyEpub;
            continue;
        }
        if (usable.isEmpty()) {
            summary.skipped.append({ book.title, all.isEmpty() ? Reason::Unavailable : Reason::Format, present });
            continue;
        }
        // Antes los que se han podido leer bien; entre ellos, el formato que mejor se convierte.
        std::stable_sort(usable.begin(), usable.end(), [&](const WorkFile &a, const WorkFile &b) {
            return a.readable != b.readable ? a.readable : formats.indexOf(a.format) < formats.indexOf(b.format);
        });
        const bool there
            = std::any_of(usable.cbegin(), usable.cend(), [](const WorkFile &f) { return QFileInfo(f.path).isFile(); });
        // De un fichero vacío Calibre saca un epub vacío, que luego parece un libro.
        const auto file = std::find_if(usable.cbegin(), usable.cend(), [](const WorkFile &f) {
            const QFileInfo info(f.path);
            return info.isFile() && info.size() > 0;
        });
        if (file == usable.cend()) {
            summary.skipped.append({ book.title, there ? Reason::Failed : Reason::Unavailable, present });
            continue;
        }
        const Names::Place place = names.placeFor(id, deviceFileName(book.title, book.authors));
        if (place.exists) {
            ++summary.already;
            summary.folder = real;
            if (summary.file.isEmpty())
                summary.file = place.file;
            const ConvertedCopy copy { id, place.file, place.known };
            if (!store.isCatalogued(place.file) || !store.joinableCopies({ copy }).isEmpty())
                summary.copies.append(copy);
            continue;
        }
        items.append({ id, book.title, book.authors, store.authorSort(id), file->path, file->format, place.file,
            QFileInfo(file->path).size() });
    }
    if (items.isEmpty())
        return summary;

    const bool created = !QFileInfo::exists(real);
    if (created && !QDir().mkdir(real))
        return stop(Stop::NotWritable);
    const auto tidy = qScopeGuard([&] {
        if (created)
            QDir().rmdir(real); // solo si se ha quedado vacía
    });
    // Si no se consigue, el libro ya está convertido; la próxima vez se le reconoce por el nombre.
    const auto remember = [&](const Item &item) {
        if (waitingWrites)
            ++*waitingWrites;
        const auto done = qScopeGuard([&] {
            if (waitingWrites)
                --*waitingWrites;
        });
        try {
            store.addConversion(item.target, item.source);
        } catch (const std::exception &) {
        }
    };

    ConversionProgress state;
    state.total = int(items.size());
    const auto report = [&](int percent) {
        state.percent = percent;
        if (progress)
            progress(state);
    };
    for (const Item &item : std::as_const(items)) {
        state.title = item.title;
        report(0);
        if (!hasSpaceFor(item, real))
            return stop(Stop::NoSpace);
        switch (convertOne(item, readers, *converter, real, cancel, report)) {
        case Outcome::Converted:
            ++summary.converted;
            summary.folder = real;
            remember(item);
            // Si vuelve a donde estaba el que se juntó con su original, ya están juntos.
            if (store.workAt(item.target) != item.workId)
                summary.copies.append({ item.workId, item.target, true });
            if (summary.converted == 1)
                summary.file = item.target;
            break;
        case Outcome::Protected:
            summary.skipped.append({ item.title, Reason::Protected, { item.format } });
            break;
        case Outcome::Failed:
            summary.skipped.append({ item.title, Reason::Failed, { item.format } });
            break;
        case Outcome::ReadError:
            summary.skipped.append({ item.title, Reason::ReadError, { item.format } });
            break;
        case Outcome::WriteError:
            return stop(Stop::NotWritable);
        case Outcome::NoSpace:
            return stop(Stop::NoSpace);
        case Outcome::NoConverter:
            return stop(Stop::NoConverter);
        case Outcome::Cancelled:
            return stop(Stop::Cancelled);
        }
        ++state.done;
    }
    state.done = state.total;
    report(0);
    return summary;
}

} // namespace libros
