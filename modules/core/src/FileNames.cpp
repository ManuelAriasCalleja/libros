#include "libros/FileNames.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/Text.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QStringList>

#include <algorithm>
#include <vector>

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
                       "|\\.(epub|mobi|pdf|docx?|rtf|html?|txt|lit)|\\.part\\d+|[-_]?\\s*(holaebook|copia))\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    const QString before = s;
    s.remove(site);
    hadSiteMark = s != before;
    // Con un tope: de un nombre hecho a propósito se podrían quitar miles.
    for (int i = 0; i < 20; ++i) {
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

// De 0 (nada que ver) a 1 (iguales, sin contar tildes, mayúsculas ni signos).
double similarity(const QString &a, const QString &b)
{
    const QString x = fold(a).left(200), y = fold(b).left(200);
    if (x.isEmpty() || y.isEmpty())
        return 0;
    if (x == y)
        return 1;
    const auto n = size_t(x.size()), m = size_t(y.size());
    if (std::max(n, m) > 2 * std::min(n, m))
        return 0;
    std::vector<int> previous(m + 1), current(m + 1);
    for (size_t j = 0; j <= m; ++j)
        previous[j] = int(j);
    for (size_t i = 1; i <= n; ++i) {
        current[0] = int(i);
        for (size_t j = 1; j <= m; ++j)
            current[j] = std::min({ previous[j] + 1, current[j - 1] + 1,
                previous[j - 1] + (x[qsizetype(i - 1)] == y[qsizetype(j - 1)] ? 0 : 1) });
        std::swap(previous, current);
    }
    return 1.0 - double(previous[m]) / double(std::max(n, m));
}

bool matches(const QString &a, const QString &b) { return similarity(a, b) >= 0.85; }

// Las mismas palabras, en cualquier orden: «Ferrán, Julio» y «Julio Ferrán».
bool sameAuthor(const QString &a, const QString &b)
{
    const AuthorName x = parseAuthor(a), y = parseAuthor(b);
    return !x.isEmpty() && !y.isEmpty() && (x.key == y.key || similarity(x.key, y.key) >= 0.88);
}

// De dos formas de escribir lo mismo, la mejor: la que lleva tildes, si no está toda en
// mayúsculas o en minúsculas.
QString betterSpelling(const QString &name, const QString &hint)
{
    const auto marks = [](const QString &s) {
        return std::count_if(s.cbegin(), s.cend(), [](QChar c) { return c.isLetter() && c.unicode() > 127; });
    };
    const auto plain = [](const QString &s) { return s == s.toUpper() || s == s.toLower(); };
    const bool broken = hint.contains(QChar(0xFFFD)) || hint.contains(QLatin1Char('_'));
    return !broken && !plain(hint) && marks(hint) > marks(name) ? hint : name;
}

// «Varios» puede ser el autor, pero también el título de una miscelánea: pesa menos que un nombre.
bool isCollective(const QString &key)
{
    return key == QLatin1String("varios") || key == QLatin1String("varios autores")
        || key == QLatin1String("autores varios");
}

// ¿Es un número (el de un catálogo, un ISBN) y no un título?
bool isJustANumber(const QString &s)
{
    static const QRegularExpression number(QStringLiteral("^[0-9][0-9Xx\\s-]{0,16}(-[0-9a-f]{8,})?$"));
    static const QRegularExpression year(QStringLiteral("^(1[5-9]|20)[0-9]{2}$")); // «1984» sí es un título
    return number.match(s).hasMatch() && !year.match(s).hasMatch();
}

} // namespace

QString repairEncoding(const QString &text)
{
    // UTF-8 leído como Latin-1, o como Windows-1252: una «Ã» o una «Â» seguidas de algo que no es una letra.
    static const QRegularExpression doubled(QStringLiteral(
        "[\\x{C2}\\x{C3}][\\x{80}-\\x{BF}\\x{20AC}\\x{201A}\\x{0192}\\x{201E}\\x{2026}\\x{2020}\\x{2021}\\x{02C6}\\x{2030}"
        "\\x{0160}\\x{2039}\\x{0152}\\x{017D}\\x{2018}\\x{2019}\\x{201C}\\x{201D}\\x{2022}\\x{2013}\\x{2014}\\x{02DC}"
        "\\x{2122}\\x{0161}\\x{203A}\\x{0153}\\x{017E}\\x{0178}]"));
    if (doubled.match(text).hasMatch()) {
        // Los signos de Windows-1252 que no están en Latin-1, del 0x80 en adelante.
        static const QString windows = QStringLiteral("\u20AC\u0081\u201A\u0192\u201E\u2026\u2020\u2021\u02C6\u2030\u0160\u2039"
                                                      "\u0152\u008D\u017D\u008F\u0090\u2018\u2019\u201C\u201D\u2022\u2013\u2014"
                                                      "\u02DC\u2122\u0161\u203A\u0153\u009D\u017E\u0178");
        QByteArray bytes;
        bool fits = true;
        for (const QChar c : text) {
            const qsizetype at = c.unicode() < 256 ? -1 : windows.indexOf(c);
            fits = fits && (c.unicode() < 256 || at >= 0);
            bytes += char(at >= 0 ? 0x80 + at : c.unicode() & 0xFF);
        }
        QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
        const QString decoded = utf8(bytes);
        if (fits && !utf8.hasError())
            return decoded;
    }
    return text;
}

QString repairText(const QString &text)
{
    const QString decoded = repairEncoding(text);
    if (decoded != text)
        return decoded;
    // La página de códigos 850 de MS-DOS leída como Latin-1. Los signos que salen no van nunca
    // pegados detrás de una letra.
    static const QHash<ushort, QChar> dos { { 0xA0, u'á' }, { 0x82, u'é' }, { 0x201A, u'é' }, { 0xA1, u'í' },
        { 0xA2, u'ó' }, { 0xA3, u'ú' }, { 0xA4, u'ñ' }, { 0x81, u'ü' } };
    static const QRegularExpression vowel(QStringLiteral("[aeiou]"));
    QString out = text;
    for (qsizetype i = 1; i < out.size(); ++i) {
        const auto it = dos.constFind(out[i].unicode());
        if (it == dos.constEnd() || !out[i - 1].isLetter())
            continue;
        // Un espacio duro puede ser un espacio de verdad: solo es una «á» si los demás espacios del
        // nombre son de los normales, va tras una consonante y la palabra sigue.
        if (out[i].unicode() == 0xA0) {
            const bool goesOn = i + 1 < out.size() && (out[i + 1].isLower() || dos.contains(out[i + 1].unicode()));
            const bool afterVowel = fold(QString(out[i - 1])).contains(vowel);
            if (!goesOn || afterVowel || out.count(QLatin1Char(' ')) < out.count(QChar(0xA0)))
                continue;
        }
        out[i] = *it;
    }
    return out;
}

NameGuess guessFromPath(const QString &relativePath, const KnownAuthor &knownAuthor, const NameHints &hints)
{
    QStringList folders;
    const QStringList pieces = relativePath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &piece : pieces)
        folders << repairText(piece);
    QString base = folders.isEmpty() ? QString() : folders.takeLast();
    const qsizetype dot = base.lastIndexOf(QLatin1Char('.'));
    if (dot > 0)
        base = base.left(dot);

    NameGuess guess;
    bool hadSiteMark = false;
    base = cleanBaseName(base, hadSiteMark);
    bool unused = false;
    const QString hintTitle = cleanBaseName(repairText(hints.title), unused);
    const QString hintAuthor = repairText(hints.author).simplified();
    // Hay ficheros cuyo título interno es el nombre entero, «Autor - Título», mejor escrito.
    if (matches(base, hintTitle))
        base = betterSpelling(base, hintTitle);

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

    // Al terminar: si el fichero dice lo mismo, queda confirmado y se escribe como mejor esté.
    const auto finish = [&] {
        if (!hintTitle.isEmpty() && matches(guess.title, hintTitle)) {
            guess.titleConfirmed = true;
            guess.title = betterSpelling(guess.title, hintTitle);
        }
        if (guess.author.isEmpty()) {
            // Sin autor en el nombre, el que diga el fichero, pero solo si ya se conoce de otros
            // libros y el título concuerda: «Administrador» no es nadie.
            if (guess.titleConfirmed && knownAuthor(parseAuthor(hintAuthor).key))
                guess.author = hintAuthor;
        }
        if (!guess.author.isEmpty() && sameAuthor(guess.author, hintAuthor)) {
            guess.authorConfirmed = true;
            // Si solo se parecen, uno de los dos tiene una errata: vale el que ya se conozca.
            const QString ours = parseAuthor(guess.author).key, theirs = parseAuthor(hintAuthor).key;
            if (ours == theirs)
                guess.author = betterSpelling(guess.author, hintAuthor);
            else if (knownAuthor(theirs) && !knownAuthor(ours))
                guess.author = hintAuthor;
        }
        return guess;
    };

    // «Título (Autor) (z-lib.org)»
    static const QRegularExpression titleAuthor(QStringLiteral("^(.+?)\\s*\\(([^()]+)\\)$"));
    const auto paren = titleAuthor.match(base);
    if (paren.hasMatch()) {
        const AuthorName author = parseAuthor(paren.captured(2));
        if (hadSiteMark || looksInverted(paren.captured(2)) || knownAuthor(author.key)) {
            guess.title = moveTrailingArticle(paren.captured(1));
            guess.author = paren.captured(2).trimmed();
            return finish();
        }
    }

    static const QRegularExpression dash(QStringLiteral("\\s+-\\s*|\\s*-\\s+"));
    QStringList parts;
    const QStringList split = base.split(dash);
    for (const QString &p : split) {
        if (!p.trimmed().isEmpty())
            parts << p.trimmed();
    }
    // «Apellido, Nombre-Título», sin espacios alrededor del guion.
    if (parts.size() == 1) {
        static const QRegularExpression tight(QStringLiteral("^([^-]+,[^-]+)-(.+)$"));
        const auto m = tight.match(base);
        if (m.hasMatch() && looksInverted(m.captured(1)))
            parts = { m.captured(1).trimmed(), m.captured(2).trimmed() };
    }
    for (QString &part : parts)
        takeSeries(part, guess);

    if (parts.size() < 2) {
        guess.title = moveTrailingArticle(parts.isEmpty() ? base : parts.first());
        guess.author = parentAuthor;
        // «Ferrán, Julio/El faro/1155.rtf»: el título es la carpeta.
        if (isJustANumber(guess.title) && folders.size() >= 2 && !parentAuthor.isEmpty()
            && folders.last() != parentAuthor)
            guess.title = moveTrailingArticle(stripFolderId(folders.last()));
        return finish();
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
        return finish();
    }

    // La carpeta de fuera es la del autor; la de dentro, o la que lleva número, la del título.
    const auto authorFolder = [&](const QString &key) {
        return folderDepth.contains(key) && !titleFolders.contains(key) ? folderDepth.value(key) : qsizetype(1000);
    };
    // Lo que diga el fichero de cuál es cuál, si coincide con una parte y no con la otra.
    const bool firstIsAuthor = sameAuthor(first, hintAuthor) || matches(last, hintTitle);
    const bool lastIsAuthor = sameAuthor(last, hintAuthor) || matches(first, hintTitle);
    // «Uno & Dos» son dos autores: basta con que se conozca a uno.
    const auto known = [&](const QString &part) {
        const QStringList names = splitAuthors(part);
        return std::any_of(names.cbegin(), names.cend(), [&](const QString &name) {
            const QString key = parseAuthor(name).key;
            return !isCollective(key) && knownAuthor(key);
        });
    };
    bool authorFirst = false;
    if (authorFolder(firstKey) != authorFolder(lastKey))
        authorFirst = authorFolder(firstKey) < authorFolder(lastKey);
    else if (titleFolders.contains(firstKey) != titleFolders.contains(lastKey))
        authorFirst = titleFolders.contains(lastKey);
    else if (firstIsAuthor != lastIsAuthor)
        authorFirst = firstIsAuthor;
    // Que sea un autor conocido pesa más que la forma: «Dime adiós, Faro» también lleva coma.
    else if (known(first) != known(last))
        authorFirst = known(first);
    else if (looksInverted(first) != looksInverted(last))
        authorFirst = looksInverted(first);
    else if (isCollective(firstKey) != isCollective(lastKey))
        authorFirst = isCollective(firstKey);
    // Si nada lo aclara, «Título - Autor», que es el orden de Calibre.

    guess.author = authorFirst ? parts.takeFirst() : parts.takeLast();
    guess.title = moveTrailingArticle(parts.join(QStringLiteral(" - ")));
    if (parseAuthor(guess.author).isEmpty())
        guess.author.clear();
    return finish();
}

} // namespace libros
