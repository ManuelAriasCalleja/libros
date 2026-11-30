#include "libros/Resolve.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/MetadataSource.hpp"
#include "libros/Text.hpp"

#include <algorithm>

namespace libros {

ResolvedBook resolveBook(const BookMetadata &embedded, const std::optional<BookMetadata> &external,
    const QString &externalSource, const QString &path, const KnownAuthor &known)
{
    ResolvedBook book;
    book.extracted = embedded;
    book.external = external;
    book.externalSource = externalSource;
    // De un fichero que no es de fiar solo se usa lo que no es una afirmación suya.
    BookMetadata reliable = embedded;
    NameHints hints;
    if (embedded.weak) {
        for (const Contributor &c : embedded.contributors) {
            if (c.role == Role::Author && hints.author.isEmpty())
                hints.author = c.name;
        }
        hints.title = embedded.title;
        reliable = BookMetadata();
        reliable.contents = embedded.contents;
        reliable.coverPath = embedded.coverPath;
    }
    book.current = external ? mergeMetadata(reliable, *external) : reliable;
    const BookMetadata &m = book.current;
    book.title = moveTrailingArticle(repairEncoding(m.title)); // «Faro, El» → «El faro»
    book.series = m.series;
    book.seriesIndex = m.seriesIndex;
    for (const Contributor &c : m.contributors) {
        const AuthorName name = parseAuthor(repairEncoding(c.name), repairEncoding(c.fileAs));
        if (!name.isEmpty() && !(c.role == Role::Author && isPlaceholderAuthor(name.key)))
            book.people.append({ name, c.role });
    }
    const bool hasAuthor = std::any_of(book.people.cbegin(), book.people.cend(),
        [](const auto &person) { return person.second == Role::Author; });
    // Hay programas que ponen el número 1 a los libros que no son de ninguna serie.
    if (book.series.isEmpty())
        book.seriesIndex.reset();
    // Un título TODO EN MAYÚSCULAS se escribe como en el nombre del fichero, si es el mismo.
    if (book.title.size() > 4 && book.title == book.title.toUpper() && book.title != book.title.toLower()) {
        const QString written = guessFromPath(path, known).title;
        if (fold(written) == fold(book.title))
            book.title = written;
    }
    if (!book.title.isEmpty() && hasAuthor)
        return book;

    book.missingTitle = book.title.isEmpty();
    book.missingAuthor = !hasAuthor;
    const NameGuess guess = guessFromPath(path, known, hints);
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
    // Si el fichero y su nombre dicen lo mismo, ya no es una suposición.
    if (guess.titleConfirmed)
        book.missingTitle = false;
    if (guess.authorConfirmed)
        book.missingAuthor = false;
    if (book.series.isEmpty() && !guess.series.isEmpty()) {
        book.series = guess.series;
        book.seriesIndex = guess.seriesIndex;
    }
    return book;
}

} // namespace libros
