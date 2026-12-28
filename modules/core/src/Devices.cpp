#include "libros/Devices.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStorageInfo>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace libros {

namespace {

bool isRemovable(const QStorageInfo &storage)
{
#if defined(Q_OS_WIN)
    return GetDriveTypeW(QDir::toNativeSeparators(storage.rootPath()).toStdWString().c_str()) == DRIVE_REMOVABLE;
#elif defined(Q_OS_LINUX)
    // Lo dice el disco, no la partición, que está en una carpeta dentro de la suya.
    const QString node = QFileInfo(QFile::decodeName(storage.device())).canonicalFilePath();
    const QString block
        = QFileInfo(QStringLiteral("/sys/class/block/") + QFileInfo(node).fileName()).canonicalFilePath();
    if (block.isEmpty())
        return false;
    for (const QString &folder : { block, QFileInfo(block).path() }) {
        QFile file(folder + QStringLiteral("/removable"));
        if (file.open(QIODevice::ReadOnly))
            return file.readAll().trimmed() == "1";
    }
    return false;
#else
    Q_UNUSED(storage)
    return false;
#endif
}

DeviceKind kindOf(const Volume &volume)
{
    const QDir root(volume.root);
    const auto has = [&](const char *path) { return root.exists(QString::fromLatin1(path)); };
    // Que empiece una palabra: un disco que se llama «Bartolino» no es un Tolino.
    const auto labelled = [&](const char *text) {
        const QRegularExpression word(QStringLiteral("(?<!\\p{L})%1").arg(QLatin1String(text)),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        return word.match(volume.label).hasMatch();
    };
    // Primero Tolino: los modernos llevan también las carpetas de Kobo.
    if (has(".tolino") || labelled("tolino"))
        return DeviceKind::Tolino;
    if (has(".kobo"))
        return DeviceKind::Kobo;
    if (has("documents") && (labelled("kindle") || has("system/version.txt") || has("system/thumbnails")))
        return DeviceKind::Kindle;
    if (labelled("pocketbook") || (has("applications") && has("system/config")))
        return DeviceKind::PocketBook;
    if (has("NOOK") || labelled("nook") || labelled("mynook"))
        return DeviceKind::Nook;
    return DeviceKind::Other;
}

QString kindName(DeviceKind kind)
{
    switch (kind) {
    case DeviceKind::Kindle:
        return QStringLiteral("Kindle");
    case DeviceKind::Kobo:
        return QStringLiteral("Kobo");
    case DeviceKind::PocketBook:
        return QStringLiteral("PocketBook");
    case DeviceKind::Tolino:
        return QStringLiteral("Tolino");
    case DeviceKind::Nook:
        return QStringLiteral("Nook");
    case DeviceKind::Other:
        break;
    }
    return {};
}

// La carpeta de libros que ya tenga; si no tiene ninguna, una propia, que se crea al copiar.
QString folderOf(const Volume &volume, DeviceKind kind)
{
    if (kind == DeviceKind::Kindle)
        return QStringLiteral("documents"); // no mira en ninguna otra
    const QDir root(volume.root);
    for (const char *name : { "NOOK/My Files/Books", "My Files/Books", "Books", "books", "eBooks", "Libros" }) {
        const QString folder = QString::fromLatin1(name);
        if (QFileInfo(root.filePath(folder)).isDir())
            return folder;
    }
    return QStringLiteral("Libros");
}

QStringList list(std::initializer_list<const char *> formats)
{
    QStringList out;
    for (const char *format : formats)
        out << QString::fromLatin1(format);
    return out;
}

} // namespace

QList<Volume> mountedVolumes()
{
    QList<Volume> volumes;
    const QList<QStorageInfo> all = QStorageInfo::mountedVolumes();
    for (const QStorageInfo &storage : all) {
        if (!storage.isValid() || !storage.isReady() || storage.isRoot())
            continue;
#ifdef Q_OS_LINUX
        // Ni los de red ni los que se inventa el sistema, que no son discos.
        if (!storage.device().startsWith("/dev/"))
            continue;
#endif
        volumes.append({ storage.rootPath(), storage.name(), isRemovable(storage), storage.isReadOnly(),
            storage.bytesAvailable() });
    }
    return volumes;
}

std::optional<Device> identifyDevice(const Volume &volume)
{
    if (!QFileInfo(volume.root).isDir())
        return std::nullopt;
    const DeviceKind kind = kindOf(volume);
    if (kind == DeviceKind::Other && !volume.removable)
        return std::nullopt; // un disco externo cualquiera
    QString name = kindName(kind);
    if (name.isEmpty())
        name = volume.label;
    if (name.isEmpty())
        name = QDir::toNativeSeparators(volume.root);
    return Device { kind, name, volume.root, folderOf(volume, kind), volume.freeBytes };
}

QStringList deviceFormats(DeviceKind kind)
{
    switch (kind) {
    case DeviceKind::Kindle:
        // Los epub no los enseña si se copian por cable.
        return list({ "azw3", "mobi", "pdf", "txt" });
    case DeviceKind::Kobo:
        return list({ "epub", "mobi", "pdf", "cbz", "cbr", "html", "rtf", "txt" });
    case DeviceKind::Tolino:
        return list({ "epub", "pdf", "txt" });
    case DeviceKind::Nook:
        return list({ "epub", "pdf" });
    case DeviceKind::PocketBook:
        return list({ "epub", "fb2", "azw3", "mobi", "pdf", "cbz", "cbr", "djvu", "docx", "doc", "rtf", "html", "chm",
            "txt" });
    case DeviceKind::Other:
        break;
    }
    // No se sabe cuál es: todo lo que abra alguno. Los comprimidos, ninguno.
    return list({ "epub", "azw3", "mobi", "fb2", "pdf", "cbz", "cbr", "cb7", "djvu", "docx", "doc", "odt", "rtf",
        "html", "chm", "lrf", "pdb", "txt" });
}

QString deviceFileName(const QString &title, const QString &authors)
{
    // El título delante: si no cabe todo, lo que se corta son los autores.
    QString name = authors.isEmpty() ? title : title + QStringLiteral(" - ") + authors;
    name = name.normalized(QString::NormalizationForm_C);
    for (QChar &c : name) {
        if (c.category() == QChar::Other_Control || QStringLiteral("<>:\"/\\|?*").contains(c))
            c = QLatin1Char(' ');
    }
    name = name.simplified();

    // Los sistemas de ficheros admiten 255 bytes: se deja sitio para la extensión, el número de
    // las copias y lo que se añade mientras se está copiando.
    constexpr qsizetype maxBytes = 180;
    while (name.toUtf8().size() > maxBytes)
        name.chop(name.size() > 1 && name.back().isLowSurrogate() ? 2 : 1);

    // Con un punto delante el fichero quedaría oculto, y Windows no admite uno al final.
    const auto trimmable = [](QChar c) { return c == QLatin1Char('.') || c.isSpace(); };
    while (!name.isEmpty() && trimmable(name.front()))
        name.remove(0, 1);
    while (!name.isEmpty() && trimmable(name.back()))
        name.chop(1);

    static const QStringList reserved { QStringLiteral("con"), QStringLiteral("prn"), QStringLiteral("aux"),
        QStringLiteral("nul"), QStringLiteral("conin$"), QStringLiteral("conout$") };
    // «Aux. Manual» es tan reservado como «Aux».
    const QString lower = name.section(QLatin1Char('.'), 0, 0).trimmed().toLower();
    const bool port = lower.size() == 4 && (lower.back().isDigit() || QStringLiteral("¹²³").contains(lower.back()))
        && (lower.startsWith(QLatin1String("com")) || lower.startsWith(QLatin1String("lpt")));
    if (name.isEmpty())
        return QStringLiteral("Libro");
    // Windows reserva estos nombres, con cualquier extensión.
    return port || reserved.contains(lower) ? QStringLiteral("Libro ") + name : name;
}

} // namespace libros
