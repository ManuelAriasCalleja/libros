#include "libros/Resolve.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/MetadataSource.hpp"

#include <algorithm>

namespace libros {

ResolvedBook resolveBook(const BookMetadata &embedded, const std::optional<BookMetadata> &external,
    const QString &externalSource, const QString &path, const KnownAuthor &known)
{
    ResolvedBook book;
    book.extracted = embedded;
    book.external = external;
    book.externalSource = externalSource;
    book.current = external ? mergeMetadata(embedded, *external) : embedded;
    const BookMetadata &m = book.current;
    book.title = m.title;
    book.series = m.series;
    book.seriesIndex = m.seriesIndex;
    for (const Contributor &c : m.contributors) {
        const AuthorName name = parseAuthor(c.name, c.fileAs);
        if (!name.isEmpty() && !(c.role == Role::Author && isPlaceholderAuthor(name.key)))
            book.people.append({ name, c.role });
    }
    const bool hasAuthor = std::any_of(book.people.cbegin(), book.people.cend(),
        [](const auto &person) { return person.second == Role::Author; });
    // Hay programas que ponen el número 1 a los libros que no son de ninguna serie.
    if (book.series.isEmpty())
        book.seriesIndex.reset();
    if (!book.title.isEmpty() && hasAuthor)
        return book;

    book.missingTitle = book.title.isEmpty();
    book.missingAuthor = !hasAuthor;
    const NameGuess guess = guessFromPath(path, known);
    if (book.title.isEmpty())
        book.title = guess.title.isEmpty() ? path.section(QLatin1Char('/'), -1) : guess.title;
    if (!hasAuthor && !guess.author.isEmpty()) {
        const QStringList names = splitAuthors(guess.author);
        for (const QString &n : names) {
            const AuthorName name = parseAuthor(n);
            if (!name.isEmpty() && !isPlaceholderAuthor(name.key))
                book.people.append({ name, Role::Author });
        }
    }
    if (book.series.isEmpty() && !guess.series.isEmpty()) {
        book.series = guess.series;
        book.seriesIndex = guess.seriesIndex;
    }
    return book;
}

} // namespace libros
