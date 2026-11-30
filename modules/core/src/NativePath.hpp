// De ruta de Qt a ruta del sistema, para lo que se hace con std::filesystem.
#pragma once

#include <QDir>
#include <QFile>
#include <QString>

#include <filesystem>

namespace libros {

inline std::filesystem::path toNativePath(const QString &path)
{
#ifdef Q_OS_WIN
    // Con el prefijo «\\?\» Windows admite rutas de más de 260 caracteres (NF-12); las de
    // red llevan el suyo.
    QString native = QDir::toNativeSeparators(QDir::cleanPath(path));
    if (native.startsWith(QLatin1String("\\\\")))
        native = QStringLiteral("\\\\?\\UNC\\") + native.mid(2);
    else
        native.prepend(QStringLiteral("\\\\?\\"));
    return std::filesystem::path(native.toStdWString());
#else
    return std::filesystem::path(QFile::encodeName(path).toStdString());
#endif
}

} // namespace libros
