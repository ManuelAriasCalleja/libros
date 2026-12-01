#include "CatalogFile.hpp"

#include "libros/Migrations.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QtEndian>

#include <algorithm>

#ifdef Q_OS_WIN
#include <io.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace libros {

QString realCatalogPath(const QString &path)
{
    QFileInfo info(path);
    // Con un tope, por si los enlaces dan vueltas.
    for (int i = 0; i < 40 && info.isSymbolicLink(); ++i)
        info = QFileInfo(info.symLinkTarget());
    return info.absoluteFilePath();
}

CatalogState inspectCatalog(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists())
        return CatalogState::Missing;
    if (!info.isFile())
        return CatalogState::Foreign;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return CatalogState::Catalog; // no se puede leer: ya lo dirá SQLite
    // Cien octetos de cabecera, y ocho de la primera página, que es la de la lista de tablas.
    const QByteArray header = file.read(108);
    if (header.isEmpty())
        return CatalogState::Empty;
    if (header.size() < 108 || !header.startsWith(QByteArray("SQLite format 3\0", 16)))
        return CatalogState::Unknown;
    const auto id = qFromBigEndian<quint32>(header.constData() + 68);
    if (id == quint32(catalogApplicationId))
        return CatalogState::Catalog;
    if (id != 0)
        return CatalogState::Foreign;
    // Sin marca: de otro programa, o uno de los nuestros que no se llegó a crear del todo.
    const auto tables = qFromBigEndian<quint16>(header.constData() + 103);
    switch (header[100]) {
    case 0x0d: // una página con las tablas
        return tables == 0 ? CatalogState::Catalog : CatalogState::Foreign;
    case 0x05: // un índice de páginas: hay muchas
        return CatalogState::Foreign;
    default:
        return CatalogState::Unknown;
    }
}

bool acquireLock(QLockFile &lock, int milliseconds)
{
    lock.setStaleLockTime(0); // lo que protege puede ser largo
    QElapsedTimer waited;
    waited.start();
    for (;;) {
        // A trozos: el programa que lo tiene puede morir mientras se espera.
        if (lock.tryLock(int(std::clamp<qint64>(milliseconds - waited.elapsed(), 0, 250))))
            return true;
        if (lock.error() != QLockFile::LockFailedError)
            return false;
        qint64 pid = 0;
        QString host, program;
        // Recién creado, durante un instante está vacío; si lleva así un rato, es de un cierre a
        // destiempo. Si alguien lo tuviera, el sistema no dejaría quitarlo.
        if (!lock.getLockInfo(&pid, &host, &program)
            && QFileInfo(lock.fileName()).lastModified().msecsTo(QDateTime::currentDateTime()) > 2000
            && lock.removeStaleLockFile() && lock.tryLock(0))
            return true;
        if (waited.elapsed() >= milliseconds)
            return false;
    }
}

bool syncFile(QFile &file)
{
    if (!file.flush())
        return false;
#ifdef Q_OS_WIN
    return _commit(file.handle()) == 0;
#else
    // Hay sistemas de ficheros que no saben hacerlo: no es un error de escritura.
    return ::fsync(file.handle()) == 0 || errno == EINVAL || errno == ENOTSUP || errno == ENOSYS;
#endif
}

void syncFolder([[maybe_unused]] const QString &folder)
{
#ifndef Q_OS_WIN
    const int fd = ::open(QFile::encodeName(folder).constData(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)::fsync(fd);
        ::close(fd);
    }
#endif
}

} // namespace libros
