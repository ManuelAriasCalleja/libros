#include "libros/DirectoryWalker.hpp"

#include "NativePath.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <vector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace libros {

namespace fs = std::filesystem;

namespace {

// Por si hay enlaces que forman un ciclo y que el sistema no presenta como enlaces (las
// «junctions» de Windows con algunas bibliotecas).
constexpr int maxDepth = 100;

// El nombre, y si se puede volver de él al original: en Linux un nombre es una ristra de
// octetos cualquiera, y puede no ser texto válido.
QString fromNativeName(const fs::path &name, bool &valid)
{
#ifdef Q_OS_WIN
    valid = true;
    return QString::fromStdWString(name.native());
#else
    const QByteArray raw = QByteArray::fromStdString(name.native());
    const QString decoded = QFile::decodeName(raw);
    // U+FFFE al principio se toma por una marca de orden de octetos, y se guardaría otra cosa.
    valid = QFile::encodeName(decoded) == raw && !decoded.startsWith(QChar(0xFFFE));
    return decoded;
#endif
}

// Papeleras y carpetas del sistema, ajustes de Calibre y las piezas de las páginas web
// guardadas: lo que hay en ellas no son libros de la colección.
bool isSystemFolder(const QString &name)
{
    static const QStringList exact { QStringLiteral("$recycle.bin"), QStringLiteral("system volume information"),
        QStringLiteral("calibre settings"), QStringLiteral("__macosx") };
    static const QStringList suffixes { QStringLiteral("_files"), QStringLiteral("_archivos"),
        QStringLiteral("_fichiers"), QStringLiteral("-dateien") };
    const QString lower = name.toLower();
    return exact.contains(lower) || std::any_of(suffixes.cbegin(), suffixes.cend(), [&](const QString &suffix) {
        return lower.size() > suffix.size() && lower.endsWith(suffix);
    });
}

// ¿Es un enlace a otra carpeta? Con MinGW, los de Windows se presentan como carpetas corrientes, y se
// recorrería dos veces lo mismo, o sin acabar. Un marcador de OneDrive no lo es.
bool isFolderLink([[maybe_unused]] const fs::path &folder)
{
#ifdef Q_OS_WIN
    WIN32_FIND_DATAW data;
    const HANDLE find = FindFirstFileW(folder.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE)
        return false;
    FindClose(find);
    return (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        && (data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT || data.dwReserved0 == IO_REPARSE_TAG_SYMLINK);
#else
    return false;
#endif
}

struct Found {
    QString name;
    fs::file_type type;
    bool valid;
};

struct Pending {
    fs::path absolute;
    QString relative;
    int depth;
    bool program; // dentro de la carpeta de un programa instalado
};

} // namespace

FolderIdentity folderIdentity([[maybe_unused]] const QString &path)
{
    FolderIdentity id;
#ifdef Q_OS_WIN
    const std::wstring native = toNativePath(path).native();
    const auto read = [&] {
        FolderIdentity found;
        const HANDLE folder = CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (folder == INVALID_HANDLE_VALUE)
            return found;
        BY_HANDLE_FILE_INFORMATION info;
        if (GetFileInformationByHandle(folder, &info)) {
            const quint64 file = (quint64(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
            if (file != 0)
                found = { info.dwVolumeSerialNumber, file };
        }
        CloseHandle(folder);
        return found;
    };
    // Hay servidores de red que se inventan el número cada vez: entonces no se sabe nada.
    id = read();
    if (!(read() == id))
        id = {};
#else
    struct stat s {};
    if (::stat(QFile::encodeName(path).constData(), &s) == 0)
        id = { quint64(s.st_dev), quint64(s.st_ino) };
#endif
    return id;
}

WalkResult walkCollection(const QString &root, const std::function<FileKind(const QString &)> &kind,
    const std::atomic<bool> *cancel, const std::function<void(qint64)> &progress)
{
    WalkResult result;
    const QFileInfo rootInfo(root);
    if (!rootInfo.isDir())
        return result;
    const FolderIdentity identity = folderIdentity(root);

    std::vector<Pending> stack;
    stack.push_back({ toNativePath(root), QString(), 0, false });
    const QString prefix = QDir::cleanPath(root) + (QDir::cleanPath(root).endsWith(QLatin1Char('/')) ? "" : "/");

    while (!stack.empty()) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.cancelled = true;
            return result;
        }
        const Pending dir = stack.back();
        stack.pop_back();

        std::error_code error;
        fs::directory_iterator it(dir.absolute, error);
        if (error) {
            if (dir.depth == 0)
                return result;
            result.unreadableDirs << dir.relative;
            continue;
        }
        if (dir.depth == 0)
            result.rootAccessible = true;

        // Primero los nombres: hasta haberlos visto todos no se sabe si es la carpeta de un
        // programa.
        std::vector<Found> found;
        bool program = dir.program;
        // De lo que se ha listado, ¿hay algo que no se ha podido mirar? Entonces no se sabe qué hay.
        bool partial = false;
        bool vanished = false;
        const FolderIdentity before = folderIdentity(prefix + dir.relative);
        const fs::directory_iterator end;
        while (it != end) {
            const fs::directory_entry &entry = *it;
            ++result.entriesSeen;
            bool valid = true;
            const QString name = fromNativeName(entry.path().filename(), valid);
            // Lo que empieza por punto es del sistema o de otros programas (papeleras,
            // «._Título.epub» de macOS, control de versiones).
            if (!name.startsWith(QLatin1Char('.')) && !isSystemFolder(name)) {
                std::error_code statError;
                const fs::file_type type = entry.symlink_status(statError).type();
                if (type == fs::file_type::not_found)
                    vanished = true;
                else if (statError)
                    partial = true;
                else
                    found.push_back({ name, type, valid });
                // La raíz nunca es un programa, aunque alguien haya dejado ahí una .dll.
                if (dir.depth > 0 && name.endsWith(QLatin1String(".dll"), Qt::CaseInsensitive))
                    program = true;
            }
            it.increment(error);
            if (error)
                break;
        }

        for (const Found &f : found) {
            const QString relative = dir.relative.isEmpty() ? f.name : dir.relative + QLatin1Char('/') + f.name;
            // Se siguen los enlaces a ficheros, pero no los enlaces a carpetas, que pueden
            // formar ciclos.
            if (f.type == fs::file_type::directory) {
                if (!f.valid)
                    result.invalidNames << relative;
                else if (const fs::path native = toNativePath(prefix + relative); dir.depth < maxDepth && !isFolderLink(native))
                    stack.push_back({ native, relative, dir.depth + 1, program });
                continue;
            }
            if (f.type != fs::file_type::regular && f.type != fs::file_type::symlink)
                continue;
            const FileKind what = kind(f.name);
            if (what == FileKind::Ignored || (what == FileKind::Ambiguous && program))
                continue;
            if (!f.valid) {
                result.invalidNames << relative;
                continue;
            }
            const QFileInfo info(prefix + relative);
            if (!info.isFile()) {
                // Un enlace puede llevar a una carpeta o a una tubería, que no son libros; si lleva a un
                // sitio donde no hay nada, puede ser un disco sin montar.
                std::error_code statError;
                const fs::file_type target = fs::status(toNativePath(prefix + relative), statError).type();
                if (target == fs::file_type::not_found && f.type == fs::file_type::regular)
                    vanished = true;
                else if (target == fs::file_type::not_found || target == fs::file_type::none
                    || target == fs::file_type::unknown)
                    result.unreadableFiles << relative;
                continue;
            }
            QList<WalkEntry> &list = what == FileKind::Sidecar ? result.sidecars : result.files;
            list.append({ relative, info.size(), info.lastModified().toMSecsSinceEpoch() });
            if (progress && result.files.size() % 500 == 0 && what != FileKind::Sidecar)
                progress(result.files.size());
        }
        // Lo que estaba en la lista y ya no está puede haberse borrado ahora mismo; pero si la carpeta
        // no es la de antes, es que se ha ido el disco donde estaba.
        if (vanished && folderIdentity(prefix + dir.relative) != before)
            partial = true;
        // Un error a media carpeta: lo visto vale, pero lo no visto no se sabe si está.
        if (error || partial)
            result.unreadableDirs << dir.relative;
    }

    // Si la raíz ha dejado de estar mientras se recorría (un disco que se desconecta), o lo que hay en
    // su lugar es otra cosa, lo que falta no significa nada.
    if (!QFileInfo(root).isDir() || folderIdentity(root) != identity
        || (result.entriesSeen > 0 && QDir(root).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System)))
        result.rootAccessible = false;
    return result;
}

} // namespace libros
