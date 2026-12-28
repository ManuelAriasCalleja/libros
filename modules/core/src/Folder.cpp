#include "Folder.hpp"

#include "NativePath.hpp"

#include <QByteArray>
#include <QChar>

#include <system_error>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace libros {

#ifdef Q_OS_WIN

namespace {

EntryType typeOf(const WIN32_FIND_DATAW &data)
{
    // Solo los enlaces de verdad: un marcador de OneDrive también es un punto de repetición, y es un
    // fichero corriente, o una carpeta corriente.
    const bool special = data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT;
    const bool symlink = special && data.dwReserved0 == IO_REPARSE_TAG_SYMLINK;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return symlink || (special && data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT) ? EntryType::FolderLink : EntryType::Folder;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DEVICE)
        return EntryType::Other;
    return symlink ? EntryType::Link : EntryType::File;
}

Presence presenceAfter(DWORD error)
{
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return Presence::Missing;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        return Presence::Forbidden;
    default:
        return Presence::Unknown;
    }
}

} // namespace

FolderListing listFolder(const QString &folder, const std::function<bool(const QString &name)> &wanted)
{
    FolderListing listing;
    std::wstring pattern = toNativePath(folder).native();
    if (!pattern.empty() && pattern.back() != L'\\')
        pattern += L'\\'; // la raíz de un disco ya la lleva
    pattern += L'*';
    WIN32_FIND_DATAW data;
    const HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        // Una carpeta tiene al menos «.» y «..», menos la raíz de un disco vacío.
        listing.opened = listing.complete = GetLastError() == ERROR_FILE_NOT_FOUND && presenceOf(folder) == Presence::Present;
        return listing;
    }
    listing.opened = true;
    do {
        const QString name = QString::fromWCharArray(data.cFileName);
        if (name == QLatin1String(".") || name == QLatin1String(".."))
            continue;
        ++listing.seen;
        if (wanted(name))
            listing.entries.push_back({ name, typeOf(data), true });
    } while (FindNextFileW(find, &data));
    listing.complete = GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(find);
    return listing;
}

Presence presenceOf(const QString &path)
{
    const std::wstring native = toNativePath(path).native();
    const DWORD attributes = GetFileAttributesW(native.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return presenceAfter(GetLastError());
    if (!(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return Presence::Present;
    // Un enlace tiene sus propios atributos: hay que llegar hasta el final.
    const HANDLE target = CreateFileW(native.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (target == INVALID_HANDLE_VALUE)
        return presenceAfter(GetLastError());
    CloseHandle(target);
    return Presence::Present;
}

#else

namespace fs = std::filesystem;

FolderListing listFolder(const QString &folder, const std::function<bool(const QString &name)> &wanted)
{
    FolderListing listing;
    std::error_code error;
    fs::directory_iterator it(toNativePath(folder), error);
    if (error)
        return listing;
    listing.opened = true;
    const fs::directory_iterator end;
    while (it != end) {
        ++listing.seen;
        // El nombre, y si se puede volver de él al original: en Linux un nombre es una ristra de octetos
        // cualquiera, y puede no ser texto válido.
        const QByteArray raw = QByteArray::fromStdString(it->path().filename().native());
        const QString name = QFile::decodeName(raw);
        if (wanted(name)) {
            // U+FFFE al principio se toma por una marca de orden de octetos, y se guardaría otra cosa.
            const bool valid = QFile::encodeName(name) == raw && !name.startsWith(QChar(0xFFFE));
            std::error_code statError;
            const fs::file_type type = it->symlink_status(statError).type();
            const EntryType what = type == fs::file_type::not_found ? EntryType::Vanished
                : statError                                         ? EntryType::Unknown
                : type == fs::file_type::directory                  ? EntryType::Folder
                : type == fs::file_type::regular                    ? EntryType::File
                : type == fs::file_type::symlink                    ? EntryType::Link
                                                                    : EntryType::Other;
            listing.entries.push_back({ name, what, valid });
        }
        it.increment(error);
        if (error)
            return listing;
    }
    listing.complete = true;
    return listing;
}

Presence presenceOf(const QString &path)
{
    std::error_code error;
    const fs::file_type type = fs::status(toNativePath(path), error).type();
    if (error == std::errc::permission_denied)
        return Presence::Forbidden;
    switch (type) {
    case fs::file_type::not_found:
        return Presence::Missing;
    case fs::file_type::none:
        return Presence::Unknown;
    case fs::file_type::unknown:
        return Presence::Forbidden;
    default:
        return Presence::Present;
    }
}

#endif

} // namespace libros
