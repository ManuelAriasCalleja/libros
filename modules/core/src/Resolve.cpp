#include "libros/Resolve.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/MetadataSource.hpp"
#include "libros/Text.hpp"

#include <algorithm>
#include <cmath>

namespace libros {

namespace {

// Los ficheros no son de fiar: un título de megas, miles de autores o letras de control acabarían en el
// catálogo, en la pantalla y en lo que se exporta.
QString cleanLine(const QString &text, qsizetype maximum)
{
    QString s = decodeEntities(text.left(maximum * 4));
    s.removeIf([](QChar c) { return (c.category() == QChar::Other_Control && !c.isSpace()) || c.unicode() == 0xFFFE; });
    return s.simplified().left(maximum);
}

BookMetadata cleaned(BookMetadata m)
{
    constexpr qsizetype most = 200;
    m.title = cleanLine(m.title, 1000);
    m.series = cleanLine(m.series, 500);
    m.publisher = cleanLine(m.publisher, 500);
    m.language = cleanLine(m.language, 50);
    m.description.truncate(50'000);
    m.description.removeIf([](QChar c) { return c.category() == QChar::Other_Control && c != QLatin1Char('\n') && c != QLatin1Char('\t'); });
    if (m.seriesIndex && !(std::abs(*m.seriesIndex) < 1e9)) // tampoco «nan»
        m.seriesIndex.reset();
    m.contributors = m.contributors.mid(0, most);
    for (Contributor &c : m.contributors) {
        c.name = cleanLine(c.name, 300);
        c.fileAs = cleanLine(c.fileAs, 300);
    }
    m.contributors.removeIf([](const Contributor &c) { return c.name.isEmpty(); });
    m.tags = m.tags.mid(0, most);
    for (QString &tag : m.tags)
        tag = cleanLine(tag, 200);
    m.tags.removeAll(QString());
    for (QString &name : m.contents)
        name = cleanLine(name, 300);
    m.contents.removeAll(QString());
    return m;
}

} // namespace

ResolvedBook resolveBook(const BookMetadata &embedded, const std::optional<BookMetadata> &external,
    const QString &externalSource, const QString &path, const KnownAuthor &known)
{
    ResolvedBook book;
    book.extracted = cleaned(embedded);
    if (external)
        book.external = cleaned(*external);
    book.externalSource = externalSource;
    // De un fichero que no es de fiar solo se usa lo que no es una afirmación suya.
    BookMetadata reliable = book.extracted;
    NameHints hints;
    if (book.extracted.weak) {
        for (const Contributor &c : book.extracted.contributors) {
            if (c.role == Role::Author && hints.author.isEmpty())
                hints.author = c.name;
        }
        hints.title = book.extracted.title;
        reliable = BookMetadata();
        reliable.contents = book.extracted.contents;
        reliable.coverPath = book.extracted.coverPath;
    }
    book.current = book.external ? mergeMetadata(reliable, *book.external) : reliable;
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
        book.title = cleanLine(guess.title.isEmpty() ? path.section(QLatin1Char('/'), -1) : guess.title, 1000);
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
