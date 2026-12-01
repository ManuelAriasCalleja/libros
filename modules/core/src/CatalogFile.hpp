// El fichero del catálogo, visto desde fuera: qué es antes de abrirlo, y con qué candado.
#pragma once

#include <QFile>
#include <QLockFile>
#include <QString>

namespace libros {

// Si la ruta es un enlace, a dónde lleva: al lado de ese fichero van el diario y el candado.
QString realCatalogPath(const QString &path);

enum class CatalogState {
    Missing,
    Empty,   // está, pero no hay nada dentro
    Catalog, // un catálogo de Libros, o uno que no se llegó a crear del todo
    Foreign, // una base de datos de otro programa, o ni siquiera un fichero
    Unknown, // ni eso: un catálogo estropeado, o un fichero de otra clase
};
// Solo lee, y no deja nada al lado: puede ser la base de datos de Calibre, dentro de una colección.
CatalogState inspectCatalog(const QString &path);

// El candado que cogen, entre programas, quien abre el catálogo y quien lo cambia por una copia.
inline QString catalogLockPath(const QString &realPath) { return realPath + QStringLiteral(".bloqueo"); }
// Un candado solo caduca si su programa ha muerto, o si se quedó vacío y nadie lo tiene.
bool acquireLock(QLockFile &lock, int milliseconds);

// Que lo escrito esté de verdad en el disco, por si se va la luz.
bool syncFile(QFile &file);
void syncFolder(const QString &folder);

} // namespace libros
