// De lo que dicen las fuentes a lo que se enseña, sin contar las correcciones del usuario.
#pragma once

#include "libros/FileNames.hpp"
#include "libros/Store.hpp"

namespace libros {

// Campo a campo: lo que dice la fuente externa, lo que dice el fichero y, si falta el título o
// el autor, lo que se deduzca del nombre (M-2).
ResolvedBook resolveBook(const BookMetadata &embedded, const std::optional<BookMetadata> &external,
    const QString &externalSource, const QString &path, const KnownAuthor &known);

} // namespace libros
