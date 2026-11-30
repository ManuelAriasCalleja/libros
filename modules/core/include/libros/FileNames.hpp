// Título y autor deducidos del nombre del fichero y de su carpeta (M-2).
#pragma once

#include <QString>

#include <functional>
#include <optional>

namespace libros {

// Lo que dice el propio fichero, cuando no es de fiar por sí solo: sirve para decidir qué parte
// del nombre es el título y cuál el autor, y para escribirlos bien si son los mismos.
struct NameHints {
    QString title;
    QString author;
};

struct NameGuess {
    QString title;
    QString author; // vacío si no hay forma de saberlo
    QString series;
    std::optional<double> seriesIndex;
    // El fichero dice lo mismo que su nombre: ya no es una suposición.
    bool titleConfirmed = false;
    bool authorConfirmed = false;
};

// ¿Es esta clave (véase AuthorName::key) la de un autor que ya se conoce por otros libros?
using KnownAuthor = std::function<bool(const QString &key)>;

// `relativePath` es la ruta dentro de la colección, con «/» como separador.
NameGuess guessFromPath(const QString &relativePath, const KnownAuthor &knownAuthor, const NameHints &hints = {});

// «Ca¤as» → «Cañas», «EdiciÃ³n» → «Edición»: nombres que pasaron por un sistema con otra
// codificación. Solo toca lo que no puede ser otra cosa.
QString repairText(const QString &text);
// Solo lo segundo, que no se confunde con nada: para lo que dice el propio libro.
QString repairEncoding(const QString &text);

} // namespace libros
