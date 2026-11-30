// Título y autor deducidos del nombre del fichero y de su carpeta (M-2).
#pragma once

#include <QString>

#include <functional>
#include <optional>

namespace libros {

struct NameGuess {
    QString title;
    QString author; // vacío si no hay forma de saberlo
    QString series;
    std::optional<double> seriesIndex;
};

// ¿Es esta clave (véase AuthorName::key) la de un autor que ya se conoce por otros libros?
using KnownAuthor = std::function<bool(const QString &key)>;

// `relativePath` es la ruta dentro de la colección, con «/» como separador.
NameGuess guessFromPath(const QString &relativePath, const KnownAuthor &knownAuthor);

} // namespace libros
