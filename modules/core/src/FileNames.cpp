#include "libros/FileNames.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/Text.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

namespace libros {

namespace {

// Quita lo que añaden los programas y los sitios de descarga: «[12345]», «(r1.3)»,
// « - v1.0», «(z-lib.org)», el número de Calibre...
QString cleanBaseName(QString s, bool &hadSiteMark)
{
    static const QRegularExpression site(
        QStringLiteral("\\s*[\\(\\[](z-?lib(rary)?(\\.\\w+)?|libgen[^)\\]]*|www\\.[^)\\]]*|epublibre)[\\)\\]]"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tail(
        QStringLiteral("\\s*(\\[\\d+\\]|\\(r\\d+(\\.\\d+)*\\)|\\(\\d+\\)|[-_]?\\s*v\\d+(\\.\\d+)+|-\\s*(epub|mobi|pdf)"
                       "|[\\(\\[](epub|mobi|pdf|doc|docx|rtf|html?|txt|lit|zip|rar)[\\)\\]]"
                       "|\\.(epub|mobi|pdf|docx?|rtf|html?|txt|lit)|\\.part\\d+)\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    const QString before = s;
    s.remove(site);
    hadSiteMark = s != before;
    for (;;) {
        const QString shorter = QString(s).remove(tail);
        if (shorter == s || shorter.trimmed().isEmpty())
            break;
        s = shorter;
    }
    s.replace(QStringLiteral("_ "), QStringLiteral(", "));
    s.replace(QLatin1Char('_'), QLatin1Char(' '));
    return s.simplified();
}

// «[La saga del faro 01] Volumen A» → serie y posición, y el resto como título.
void takeSeries(QString &part, NameGuess &guess)
{
    static const QRegularExpression bracket(QStringLiteral("^\\[(.+?)[\\s#]+(\\d+(?:[.,]\\d+)?)\\]\\s*(.+)$"));
    const auto m = bracket.match(part);
    if (!m.hasMatch())
        return;
    guess.series = m.captured(1).trimmed();
    guess.seriesIndex = m.captured(2).replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
    part = m.captured(3).trimmed();
}

QString stripFolderId(QString name)
{
    static const QRegularExpression id(QStringLiteral("\\s*\\(\\d+\\)$"));
    name.remove(id);
    return name.trimmed();
}

} // namespace

NameGuess guessFromPath(const QString &relativePath, const KnownAuthor &knownAuthor)
{
    QStringList folders = relativePath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString base = folders.isEmpty() ? QString() : folders.takeLast();
    const qsizetype dot = base.lastIndexOf(QLatin1Char('.'));
    if (dot > 0)
        base = base.left(dot);

    NameGuess guess;
    bool hadSiteMark = false;
    base = cleanBaseName(base, hadSiteMark);

    // Los nombres de las carpetas que contienen el fichero, como posibles autores.
    QHash<QString, qsizetype> folderDepth; // clave → nivel de la carpeta, de fuera adentro
    QSet<QString> titleFolders;            // «Niebla Azul (2050)»: Calibre pone así los títulos
    QString parentAuthor;
    for (qsizetype i = folders.size() - 1; i >= 0 && i >= folders.size() - 3; --i) {
        const QString folder = stripFolderId(folders[i]);
        const AuthorName author = parseAuthor(folder);
        if (author.isEmpty() || author.key.size() < 3)
            continue;
        folderDepth.insert(author.key, i);
        if (folder != folders[i].trimmed()) {
            titleFolders.insert(author.key);
            continue;
        }
        if (parentAuthor.isEmpty() && (looksInverted(folder) || knownAuthor(author.key)))
            parentAuthor = folder;
    }

    // «Título (Autor) (z-lib.org)»
    static const QRegularExpression titleAuthor(QStringLiteral("^(.+?)\\s*\\(([^()]+)\\)$"));
    const auto paren = titleAuthor.match(base);
    if (paren.hasMatch()) {
        const AuthorName author = parseAuthor(paren.captured(2));
        if (hadSiteMark || looksInverted(paren.captured(2)) || knownAuthor(author.key)) {
            guess.title = moveTrailingArticle(paren.captured(1));
            guess.author = paren.captured(2).trimmed();
            return guess;
        }
    }

    static const QRegularExpression dash(QStringLiteral("\\s+-\\s*|\\s*-\\s+"));
    QStringList parts;
    const QStringList pieces = base.split(dash);
    for (const QString &p : pieces) {
        if (!p.trimmed().isEmpty())
            parts << p.trimmed();
    }
    for (QString &part : parts)
        takeSeries(part, guess);

    if (parts.size() < 2) {
        guess.title = moveTrailingArticle(parts.isEmpty() ? base : parts.first());
        guess.author = parentAuthor;
        return guess;
    }

    const QString first = parts.first();
    const QString last = parts.last();
    const QString firstKey = parseAuthor(first).key;
    const QString lastKey = parseAuthor(last).key;

    // Hay programas que repiten el autor al principio y al final.
    if (parts.size() > 2 && firstKey == lastKey) {
        parts.removeLast();
        guess.author = first;
        parts.removeFirst();
        guess.title = moveTrailingArticle(parts.join(QStringLiteral(" - ")));
        return guess;
    }

    // La carpeta de fuera es la del autor; la de dentro, o la que lleva número, la del título.
    const auto authorFolder = [&](const QString &key) {
        return folderDepth.contains(key) && !titleFolders.contains(key) ? folderDepth.value(key) : qsizetype(1000);
    };
    bool authorFirst = false;
    if (authorFolder(firstKey) != authorFolder(lastKey))
        authorFirst = authorFolder(firstKey) < authorFolder(lastKey);
    else if (titleFolders.contains(firstKey) != titleFolders.contains(lastKey))
        authorFirst = titleFolders.contains(lastKey);
    else if (looksInverted(first) != looksInverted(last))
        authorFirst = looksInverted(first);
    else if (knownAuthor(firstKey) != knownAuthor(lastKey))
        authorFirst = knownAuthor(firstKey);
    // Si nada lo aclara, «Título - Autor», que es el orden de Calibre.

    guess.author = authorFirst ? parts.takeFirst() : parts.takeLast();
    guess.title = moveTrailingArticle(parts.join(QStringLiteral(" - ")));
    if (parseAuthor(guess.author).isEmpty())
        guess.author.clear();
    return guess;
}

} // namespace libros
