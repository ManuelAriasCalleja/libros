#include "libros/AuthorNames.hpp"

#include "libros/Text.hpp"

#include <QRegularExpression>
#include <QSet>

namespace libros {

namespace {

// Une las iniciales sueltas: «a b c ferran» → «abc ferran», para que «A.B.C.», «A. B. C.»
// y «ABC» den la misma clave.
QString joinInitials(const QString &folded)
{
    const QStringList words = folded.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList out;
    bool previousInitial = false;
    for (const QString &word : words) {
        const bool initial = word.size() == 1 && word[0].isLetter();
        if (initial && previousInitial)
            out.last() += word;
        else
            out << word;
        previousInitial = initial;
    }
    return out.join(QLatin1Char(' '));
}

// Tratamientos, sufijos y fechas que acompañan al nombre: «Ferrán, Julio, Sir, 1871-1932».
bool isNameDecoration(const QString &part)
{
    static const QRegularExpression dates(QStringLiteral("^\\d{3,4}\\??\\s*-"));
    static const QSet<QString> words { QStringLiteral("sir"), QStringLiteral("dr"), QStringLiteral("dra"),
        QStringLiteral("prof"), QStringLiteral("jr"), QStringLiteral("sr"), QStringLiteral("ph d"),
        QStringLiteral("phd"), QStringLiteral("lord"), QStringLiteral("baron"), QStringLiteral("ii"),
        QStringLiteral("iii") };
    return dates.match(part).hasMatch() || words.contains(fold(part));
}

bool isArticle(const QString &folded)
{
    static const QSet<QString> articles { QStringLiteral("el"), QStringLiteral("la"), QStringLiteral("los"),
        QStringLiteral("las"), QStringLiteral("un"), QStringLiteral("una"), QStringLiteral("unos"),
        QStringLiteral("unas"), QStringLiteral("the"), QStringLiteral("a"), QStringLiteral("an"),
        QStringLiteral("le"), QStringLiteral("les") };
    return articles.contains(folded);
}

// «Ferrán_ Julio» → «Ferrán, Julio»: hay programas que cambian la coma por un
// guion bajo al poner nombre a las carpetas.
QString restorePunctuation(QString s)
{
    static const QRegularExpression parens(QStringLiteral("\\([^)]*\\)|\\[[^\\]]*\\]"));
    s.remove(parens);
    s.replace(QStringLiteral("_ "), QStringLiteral(", "));
    s.replace(QLatin1Char('_'), QLatin1Char(' '));
    return s.simplified();
}

QStringList nameParts(const QString &restored)
{
    QStringList parts;
    const QStringList raw = restored.split(QLatin1Char(','));
    for (const QString &p : raw) {
        const QString t = p.trimmed();
        if (!t.isEmpty())
            parts << t;
    }
    while (parts.size() > 1 && isNameDecoration(parts.last()))
        parts.removeLast();
    return parts;
}

} // namespace

AuthorName parseAuthor(const QString &raw, const QString &fileAs)
{
    const QStringList parts = nameParts(restorePunctuation(raw));
    AuthorName name;
    if (parts.isEmpty())
        return name;

    if (parts.size() == 2) {
        name.display = parts[1] + QLatin1Char(' ') + parts[0];
        name.sort = parts[0] + QStringLiteral(", ") + parts[1];
        name.key = joinInitials(fold(name.display));
        return name;
    }

    name.display = parts.join(QStringLiteral(", "));
    name.key = joinInitials(fold(name.display));
    if (parts.size() > 2) {
        name.sort = name.display;
        return name;
    }

    const QStringList sortParts = nameParts(restorePunctuation(fileAs));
    if (sortParts.size() == 2
        && joinInitials(fold(sortParts[1] + QLatin1Char(' ') + sortParts[0])) == name.key) {
        name.sort = sortParts[0] + QStringLiteral(", ") + sortParts[1];
        return name;
    }
    // Sin más datos, el apellido es la última palabra.
    const qsizetype space = name.display.lastIndexOf(QLatin1Char(' '));
    name.sort = space < 0 ? name.display
                          : name.display.mid(space + 1) + QStringLiteral(", ") + name.display.left(space);
    return name;
}

QStringList splitAuthors(const QString &raw)
{
    static const QRegularExpression separators(QStringLiteral("\\s*(?:&|;)\\s*"));
    QStringList out;
    const QStringList pieces = raw.split(separators, Qt::SkipEmptyParts);
    for (const QString &piece : pieces) {
        const QString t = piece.simplified();
        if (!t.isEmpty())
            out << t;
    }
    return out;
}

bool isPlaceholderAuthor(const QString &key)
{
    static const QSet<QString> placeholders { QStringLiteral("desconocido"), QStringLiteral("autor desconocido"),
        QStringLiteral("unknown"), QStringLiteral("unknown author"), QStringLiteral("sin autor"),
        QStringLiteral("index"), QStringLiteral("author") };
    return placeholders.contains(key);
}

bool looksInverted(const QString &text)
{
    const QStringList parts = nameParts(restorePunctuation(text));
    if (parts.size() != 2)
        return false;
    const QString first = fold(parts[1]);
    if (isArticle(first))
        return false;
    const auto words = [](const QString &s) { return s.count(QLatin1Char(' ')) + 1; };
    return words(fold(parts[0])) <= 3 && words(first) <= 4;
}

} // namespace libros
