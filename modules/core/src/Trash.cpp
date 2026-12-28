#include "libros/Trash.hpp"

#include "FileContents.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStorageInfo>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <vector>
#else
#include <unistd.h>
#endif

namespace libros {

namespace {

class SystemTrash : public Trash {
public:
    bool isAvailable(const QString &path) override
    {
#ifdef Q_OS_WIN
        // Solo los discos fijos, que incluyen los externos. Qt pide que no se borre del todo, pero lo que
        // contesta Windows es que se reciclará «si es posible».
        const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
        std::vector<wchar_t> volume(native.size() + MAX_PATH + 1);
        return GetVolumePathNameW(native.c_str(), volume.data(), DWORD(volume.size()))
            && GetDriveTypeW(volume.data()) == DRIVE_FIXED;
#else
        // Fuera del disco de la carpeta personal, la papelera es una carpeta en la raíz del otro: está, o se
        // tiene que poder crear.
        const QStorageInfo storage(path);
        if (!storage.isValid() || storage.isReadOnly())
            return false;
        if (storage == QStorageInfo(QDir::homePath()))
            return true;
        const QString root = storage.rootPath();
        const QFileInfo shared(root + QStringLiteral("/.Trash"));
        const QFileInfo own(root + QStringLiteral("/.Trash-") + QString::number(::getuid()));
        return (shared.isDir() && !shared.isSymLink() && shared.isWritable())
            || (own.exists() ? own.isDir() && own.isWritable() : QFileInfo(root).isWritable());
#endif
    }

    std::optional<QString> move(const QString &path) override
    {
        QString trashed;
        if (!QFile::moveToTrash(path, &trashed))
            return std::nullopt;
        // En una carpeta de la que no deja quitar nada puede haberse quedado también donde estaba. Pero lo que hay
        // ahora puede ser otra cosa que acaban de dejar: sobra lo de la papelera solo si es lo mismo.
        if (trashed.isEmpty() || !haveSameContents(path, trashed))
            return trashed;
        if (QFile::remove(trashed))
            forget(trashed);
        return std::nullopt;
    }

    bool restore(const QString &trashed, const QString &path) override
    {
        // `rename` no pisa lo que haya.
        if (trashed.isEmpty() || !QFile::rename(trashed, path))
            return false;
        forget(trashed);
        return true;
    }

private:
    // El apunte que el sistema guarda de cada fichero, con el sitio del que vino: sin él, sobra.
    static void forget(const QString &trashed)
    {
        const QFileInfo info(trashed);
#ifdef Q_OS_WIN
        // «$RXXXXXX.epub» y «$IXXXXXX.epub».
        if (info.fileName().startsWith(QLatin1String("$R")))
            QFile::remove(info.absolutePath() + QStringLiteral("/$I") + info.fileName().mid(2));
#else
        // «files/Título.epub» e «info/Título.epub.trashinfo».
        const QDir files = info.absoluteDir();
        if (files.dirName() == QLatin1String("files"))
            QFile::remove(files.absoluteFilePath(QStringLiteral("../info/%1.trashinfo").arg(info.fileName())));
#endif
    }
};

} // namespace

std::shared_ptr<Trash> systemTrash() { return std::make_shared<SystemTrash>(); }

} // namespace libros
