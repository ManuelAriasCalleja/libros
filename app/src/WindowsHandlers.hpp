// Los programas instalados en Windows que abren un tipo de fichero: los que saldrían en «Abrir con».
#pragma once

#include "Viewers.hpp"

namespace libros {

// Sin ordenar. El formato se llama como su extensión principal.
QList<Viewer> windowsViewers(const QString &format);
bool openWithWindowsViewer(const Viewer &viewer, const QString &format, const QString &path);

} // namespace libros
