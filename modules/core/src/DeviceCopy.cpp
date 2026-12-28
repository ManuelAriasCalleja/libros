#include "libros/DeviceCopy.hpp"

#include "FileContents.hpp"
#include "Inside.hpp"
#include "libros/Text.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>

#include <algorithm>

namespace libros {

namespace {

struct Item {
    QString title;
    QString source;
    QString target;
    qint64 size = 0;
};

enum class CopyResult { Ok, ReadError, WriteError, Cancelled };

bool isSet(const std::atomic<bool> *flag) { return flag && flag->load(std::memory_order_relaxed); }

// El mismo eReader, como está ahora: puede haberse desconectado desde que se eligió, y entonces
// su ruta puede no existir o ser de otro.
std::optional<std::pair<Volume, Device>> findAgain(const Device &device, const VolumeLister &volumes)
{
    const QList<Volume> all = volumes();
    for (const Volume &volume : all) {
        if (volume.root != device.root)
            continue;
        const std::optional<Device> found = identifyDevice(volume);
        if (found && found->kind == device.kind && found->name == device.name)
            return std::pair(volume, *found);
    }
    return std::nullopt;
}

// La extensión que tenía, si es una de las de su formato; si estaba mal puesta, la buena.
QString suffixFor(const WorkFile &file, const ReaderRegistry &readers)
{
    if (file.format == QLatin1String("epub") && file.path.endsWith(QLatin1String(".kepub.epub"), Qt::CaseInsensitive))
        return QStringLiteral("kepub.epub"); // Kobo los distingue por el nombre
    const QString extension = extensionOf(file.path);
    const FormatReader *reader = readers.byExtension(extension);
    return reader && reader->format() == file.format ? extension : file.format;
}

// Dónde copiarlo; vacío si ya está. Si hay otro con su nombre, se numera. `taken`: los de esta tanda, y de qué fichero
// sale cada uno.
QString targetFor(const QString &folder, const QString &name, const QString &suffix, const QString &source,
    QHash<QString, QString> &taken, const std::atomic<bool> *cancel)
{
    for (int i = 1;; ++i) {
        const QString file = i == 1 ? QStringLiteral("%1.%2").arg(name, suffix)
                                    : QStringLiteral("%1 (%2).%3").arg(name, QString::number(i), suffix);
        const QString path = folder + QLatin1Char('/') + file;
        // Enteros: una copia que se quedó a medias puede empezar y acabar bien.
        if (const auto other = taken.constFind(pathKey(file)); other != taken.constEnd()) {
            if (haveSameContents(source, *other, cancel))
                return {};
            continue;
        }
        // Un enlace que no lleva a nada también ocupa el nombre: se escribiría donde él dice.
        const QFileInfo info(path);
        if (!info.exists() && !info.isSymLink()) {
            taken.insert(pathKey(file), source);
            return path;
        }
        if (haveSameContents(source, path, cancel))
            return {};
        if (isSet(cancel))
            return {};
    }
}

// QSaveFile escribe con otro nombre y lo cambia al acabar, con los datos ya en el disco: si se
// corta, en el eReader no queda un libro a medias.
CopyResult copyFile(const Item &item, const std::atomic<bool> *cancel, const std::function<void(qint64)> &copied)
{
    QFile in(item.source);
    if (!in.open(QIODevice::ReadOnly))
        return CopyResult::ReadError;
    QSaveFile out(item.target);
    if (!out.open(QIODevice::WriteOnly))
        return CopyResult::WriteError;
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    const qint64 expected = in.size();
    qint64 total = 0;
    for (;;) {
        if (isSet(cancel))
            return CopyResult::Cancelled;
        const qint64 n = in.read(buffer.data(), buffer.size());
        if (n < 0)
            return CopyResult::ReadError;
        if (n == 0)
            break;
        if (out.write(buffer.constData(), n) != n)
            return CopyResult::WriteError;
        total += n;
        copied(n);
    }
    if (total != expected)
        return CopyResult::ReadError; // se ha acortado mientras se leía
    // `commit` también espera, pero no dice si ha fallado.
    return syncToDisk(out) && out.commit() ? CopyResult::Ok : CopyResult::WriteError;
}

} // namespace

CopySummary copyToDevice(Store &store, const ReaderRegistry &readers, const Device &device,
    const QList<qint64> &workIds, const VolumeLister &volumes, const std::atomic<bool> *cancel,
    const std::function<void(const CopyProgress &)> &progress)
{
    using Stop = CopySummary::Stop;
    using Reason = SkippedBook::Reason;
    CopySummary summary;
    const auto stop = [&](Stop reason) {
        summary.stop = reason;
        return summary;
    };

    const auto found = findAgain(device, volumes);
    if (!found)
        return stop(Stop::Disconnected);
    const auto &[volume, current] = *found;
    const QString root = QFileInfo(current.root).canonicalFilePath();
    const QString plain = QDir::cleanPath(root + QLatin1Char('/') + current.folder);
    // Donde se escribe de verdad: puede ser un enlace a una colección, o la colección un enlace a esto.
    const QString real = QFileInfo(plain).canonicalFilePath();
    const QString folder = real.isEmpty() ? plain : real;
    if (const std::optional<Collection> collection = collectionAt(store, folder)) {
        summary.collection = collection->name;
        return stop(Stop::InsideCollection);
    }
    if (volume.readOnly)
        return stop(Stop::NotWritable);

    // Primero se decide todo, para saber si cabe antes de empezar.
    const QStringList formats = deviceFormats(current.kind);
    QList<Item> items;
    QHash<QString, QString> taken;
    CopyProgress state;
    // Lo que ocupa de más cada fichero, por pequeño que sea, en un disco FAT grande.
    constexpr qint64 overhead = 64 * 1024;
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
        for (const WorkFile &file : all) {
            if (formats.contains(file.format))
                usable << file;
            if (!present.contains(file.format))
                present << file.format;
        }
        if (usable.isEmpty()) {
            summary.skipped.append({ book.title, all.isEmpty() ? Reason::Unavailable : Reason::Format, present });
            continue;
        }
        // Antes los que se han podido leer bien; entre ellos, el formato que mejor le va.
        std::stable_sort(usable.begin(), usable.end(), [&](const WorkFile &a, const WorkFile &b) {
            return a.readable != b.readable ? a.readable : formats.indexOf(a.format) < formats.indexOf(b.format);
        });
        // Se mira si está de verdad: lo que dice el catálogo es de la última vez que se escaneó.
        const bool there = std::any_of(
            usable.cbegin(), usable.cend(), [](const WorkFile &f) { return QFileInfo(f.path).isFile(); });
        const auto file = std::find_if(usable.cbegin(), usable.cend(), [](const WorkFile &f) {
            const QFileInfo info(f.path);
            return info.isFile() && info.size() > 0; // uno vacío no es un libro
        });
        if (file == usable.cend()) {
            summary.skipped.append({ book.title, there ? Reason::ReadError : Reason::Unavailable, present });
            continue;
        }
        const QString target = targetFor(
            folder, deviceFileName(book.title, book.authors), suffixFor(*file, readers), file->path, taken, cancel);
        if (isSet(cancel))
            return stop(Stop::Cancelled);
        if (target.isEmpty()) {
            ++summary.already;
            continue;
        }
        items.append({ book.title, file->path, target, QFileInfo(file->path).size() });
        state.totalBytes += items.last().size;
    }
    if (items.isEmpty())
        return summary;
    summary.neededBytes = state.totalBytes + overhead * items.size();
    summary.freeBytes = volume.freeBytes;
    if (volume.freeBytes >= 0 && summary.neededBytes > volume.freeBytes)
        return stop(Stop::NoSpace);

    // Sin crear nunca la raíz: si se acaba de desconectar, sería una carpeta en el ordenador.
    if (!QFileInfo(folder).isDir() && !QDir(root).mkdir(current.folder))
        return stop(findAgain(device, volumes) ? Stop::NotWritable : Stop::Disconnected);

    state.total = int(items.size());
    QElapsedTimer sinceReport;
    const auto report = [&](bool always) {
        // Con libros pequeños serían miles de avisos por segundo.
        if (!progress || (!always && sinceReport.isValid() && sinceReport.elapsed() < 50))
            return;
        progress(state);
        sinceReport.start();
    };
    int failures = 0; // seguidos
    qint64 before = 0;
    for (const Item &item : items) {
        state.title = item.title;
        report(state.done == 0);
        const CopyResult result = copyFile(item, cancel, [&](qint64 n) {
            state.bytes += n;
            report(false);
        });
        before += item.size;
        state.bytes = before; // también si se ha saltado
        ++state.done;
        switch (result) {
        case CopyResult::Ok:
            ++summary.copied;
            failures = 0;
            break;
        case CopyResult::Cancelled:
            return stop(Stop::Cancelled);
        case CopyResult::ReadError:
            summary.skipped.append({ item.title, Reason::ReadError, {} });
            break;
        case CopyResult::WriteError: {
            const auto now = findAgain(device, volumes);
            if (!now)
                return stop(Stop::Disconnected);
            if (now->first.freeBytes >= 0 && now->first.freeBytes < item.size + overhead) {
                summary.neededBytes = item.size + overhead;
                summary.freeBytes = now->first.freeBytes;
                return stop(Stop::NoSpace);
            }
            summary.skipped.append({ item.title, Reason::WriteError, {} });
            // Uno puede fallar por sí mismo; varios seguidos, es el eReader.
            if (++failures == 3)
                return stop(Stop::NotWritable);
            break;
        }
        }
    }
    report(true);
    return summary;
}

} // namespace libros
