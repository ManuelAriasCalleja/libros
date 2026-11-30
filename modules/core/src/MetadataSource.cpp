#include "libros/MetadataSource.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/Text.hpp"

namespace libros {

BookMetadata mergeMetadata(const BookMetadata &file, const BookMetadata &external)
{
    BookMetadata m = file;
    const auto take = [](QString &target, const QString &value) {
        if (!value.isEmpty())
            target = value;
    };
    // «Desconocido» no es un título ni un autor: no debe tapar los de verdad.
    if (!isPlaceholderAuthor(fold(external.title)))
        take(m.title, external.title);
    QList<Contributor> people;
    bool author = false;
    for (const Contributor &c : external.contributors) {
        const QString key = parseAuthor(c.name).key;
        if (key.isEmpty() || isPlaceholderAuthor(key))
            continue;
        author = author || c.role == Role::Author;
        people << c;
    }
    if (author) {
        // Calibre no guarda traductores ni ilustradores: se conservan los del fichero.
        for (const Contributor &c : file.contributors) {
            if (c.role != Role::Author)
                people << c;
        }
        m.contributors = people;
    }
    if (!external.series.isEmpty()) {
        m.series = external.series;
        m.seriesIndex = external.seriesIndex;
    }
    take(m.language, external.language);
    take(m.isbn, external.isbn);
    take(m.publisher, external.publisher);
    take(m.date, external.date);
    take(m.description, external.description);
    if (!external.tags.isEmpty())
        m.tags = external.tags;
    if (external.rating)
        m.rating = external.rating;
    return m;
}

} // namespace libros
