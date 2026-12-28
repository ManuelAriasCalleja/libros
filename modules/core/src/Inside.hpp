// Si una carpeta es parte de otra, para no escribir nunca en las colecciones.
#pragma once

#include "libros/Store.hpp"

#include <QString>

namespace libros {

#ifdef Q_OS_LINUX
constexpr Qt::CaseSensitivity pathCase = Qt::CaseSensitive;
#else
constexpr Qt::CaseSensitivity pathCase = Qt::CaseInsensitive;
#endif

// Por la ruta.
bool isInside(const QString &path, const QString &folder);

// La misma carpeta puede tener dos rutas: montada en otro sitio, o con otras mayúsculas en un disco de
// Windows. Se mira qué carpeta es, subiendo desde `folder`.
bool isSameOrInside(const QString &folder, const QString &root);

// La colección de la que es parte la carpeta, si lo es de alguna. `real` va sin enlaces, y puede no existir.
std::optional<Collection> collectionAt(Store &store, const QString &real);

} // namespace libros
