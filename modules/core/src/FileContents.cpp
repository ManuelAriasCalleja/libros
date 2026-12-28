#include "FileContents.hpp"

#include "libros/WatchedFile.hpp"

#ifdef Q_OS_WIN
#include <io.h>
#include <qt_windows.h>
#else
#include <cerrno>
#include <unistd.h>
#endif

#include <algorithm>

namespace libros {

bool haveSameContents(const QString &a, const QString &b, const std::atomic<bool> *cancel)
{
    WatchedFile first(a);
    WatchedFile second(b);
    if (!first.open(QIODevice::ReadOnly) || !second.open(QIODevice::ReadOnly) || first.size() != second.size())
        return false;
    constexpr qint64 block = 1 << 20;
    for (qint64 left = first.size(); left > 0;) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            return false;
        const QByteArray one = first.read(std::min(block, left));
        if (one.isEmpty() || one != second.read(one.size()) || first.failed || second.failed)
            return false;
        left -= one.size();
    }
    return true;
}

bool syncToDisk(QFileDevice &file)
{
    if (!file.flush())
        return false;
    const int descriptor = file.handle();
    if (descriptor < 0)
        return true; // no hay a quién preguntárselo
#ifdef Q_OS_WIN
    // Hay unidades de red que no lo admiten.
    return ::FlushFileBuffers(HANDLE(::_get_osfhandle(descriptor))) || ::GetLastError() == ERROR_INVALID_FUNCTION
        || ::GetLastError() == ERROR_NOT_SUPPORTED;
#else
    while (::fsync(descriptor) != 0) {
        if (errno == EINTR)
            continue;
        return errno == EINVAL || errno == ENOTSUP || errno == ENOSYS;
    }
    return true;
#endif
}

} // namespace libros
