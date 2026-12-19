// Correcciones del usuario sobre los metadatos (M-3 a M-6). Nada de esto toca los ficheros:
// todo vive en el catálogo y todo se puede deshacer (I-7).
#pragma once

#include "libros/AuthorNames.hpp"
#include "libros/Metadata.hpp"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace libros {

// Lo que se cambia en uno o en varios libros: solo los campos que tienen valor. Un valor vacío
// borra el dato, que no es lo mismo que no tocarlo.
struct BookEdit {
    std::optional<QString> title;
    std::optional<QStringList> authors; // solo los autores; traductores e ilustradores se conservan
    std::optional<QString> series;
    std::optional<std::optional<double>> seriesIndex;
    std::optional<QString> description;
    std::optional<QString> language;
    std::optional<QString> publisher;
    std::optional<QString> date;
    std::optional<QString> isbn;
    std::optional<QStringList> tags; // las que deben quedar
    QStringList addTags;             // para varios libros: añadir y quitar sin tocar las demás
    QStringList removeTags;

    bool isEmpty() const
    {
        return !title && !authors && !series && !seriesIndex && !description && !language && !publisher && !date
            && !isbn && !tags && addTags.isEmpty() && removeTags.isEmpty();
    }
};

enum class ChangeType { Edit, Confirm, Reset, Group, Split, Reject, MergeAuthors, RenameAuthor, SaveSearch, DeleteSearch };

// Una operación que se puede deshacer.
struct Change {
    qint64 id = 0;
    ChangeType type = ChangeType::Edit;
    int count = 0;  // a cuántos libros, grupos o autores afectó
    QString name;   // el título o el nombre, si era uno solo
    qint64 work = 0; // el libro, si era uno solo
};

// Por qué dos libros parecen el mismo.
enum class DuplicateReason { Identical, SameTitle, SameIsbn };

// Un grupo de libros que parecen el mismo (M-6).
struct DuplicateGroup {
    DuplicateReason reason = DuplicateReason::SameTitle;
    QList<qint64> workIds;
    QString title; // el del primero, para la lista
    // Se puede agrupar sin mirarlo: mismo contenido, o mismo título y autor. Los que solo
    // coinciden en el ISBN no, porque hay ISBN mal puestos.
    bool safe = true;
};

struct AuthorInfo {
    qint64 id = 0;
    QString name;
    QString sort;
    qint64 books = 0;
};

// Grupos de autores que podrían ser la misma persona: las mismas palabras en otro orden, un
// nombre con iniciales, o una letra cambiada. Son sugerencias: decide el usuario (M-5).
QList<QList<qint64>> similarAuthors(const QList<AuthorInfo> &authors);

} // namespace libros
