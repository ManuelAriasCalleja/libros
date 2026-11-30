#include "libros/Text.hpp"

#include <QRegularExpression>
#include <QSet>

namespace libros {

namespace {

// Letras que la descomposición de Unicode no separa de su adorno.
QString expandSpecial(char32_t c)
{
    switch (c) {
    case U'ß':
        return QStringLiteral("ss");
    case U'æ':
        return QStringLiteral("ae");
    case U'œ':
        return QStringLiteral("oe");
    case U'ø':
        return QStringLiteral("o");
    case U'ł':
        return QStringLiteral("l");
    case U'đ':
    case U'ð':
        return QStringLiteral("d");
    case U'þ':
        return QStringLiteral("th");
    case U'ı':
        return QStringLiteral("i");
    case U'ª':
        return QStringLiteral("a");
    case U'º':
        return QStringLiteral("o");
    default:
        return {};
    }
}

} // namespace

QString fold(const QString &text)
{
    const QString decomposed = text.normalized(QString::NormalizationForm_KD).toLower();
    QString out;
    out.reserve(decomposed.size());
    bool pendingSpace = false;
    const QList<uint> points = decomposed.toUcs4();
    for (const uint point : points) {
        const auto c = static_cast<char32_t>(point);
        if (QChar::isMark(c))
            continue;
        if (!QChar::isLetterOrNumber(c)) {
            pendingSpace = true;
            continue;
        }
        if (pendingSpace && !out.isEmpty())
            out += QLatin1Char(' ');
        pendingSpace = false;
        const QString special = expandSpecial(c);
        if (!special.isEmpty())
            out += special;
        else
            out += QChar::fromUcs4(c);
    }
    return out;
}

QString pathKey(const QString &path)
{
    return path.normalized(QString::NormalizationForm_C).toCaseFolded().normalized(QString::NormalizationForm_C);
}

QString matchExpression(const QString &userText)
{
    const QStringList words = fold(userText).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    QStringList terms;
    terms.reserve(words.size());
    // `fold` solo deja letras y números, así que las comillas bastan para que ninguna
    // palabra (AND, OR, NEAR...) se tome por un operador de FTS5.
    for (const QString &word : words)
        terms << QLatin1Char('"') + word + QStringLiteral("\"*");
    return terms.join(QLatin1Char(' '));
}

QString titleSortKey(const QString &title, const QString &language)
{
    static const QSet<QString> spanish { QStringLiteral("el"), QStringLiteral("la"), QStringLiteral("los"),
        QStringLiteral("las"), QStringLiteral("un"), QStringLiteral("una"), QStringLiteral("unos"),
        QStringLiteral("unas") };
    static const QSet<QString> english { QStringLiteral("the"), QStringLiteral("a"), QStringLiteral("an") };
    static const QSet<QString> french { QStringLiteral("le"), QStringLiteral("la"), QStringLiteral("les"),
        QStringLiteral("l"), QStringLiteral("un"), QStringLiteral("une"), QStringLiteral("des") };
    static const QSet<QString> catalan { QStringLiteral("el"), QStringLiteral("la"), QStringLiteral("els"),
        QStringLiteral("les"), QStringLiteral("l"), QStringLiteral("un"), QStringLiteral("una") };

    // «Faro, El» se ordena igual que «El faro».
    const QString key = fold(moveTrailingArticle(title));
    const qsizetype space = key.indexOf(QLatin1Char(' '));
    if (space < 0)
        return key;
    const QString first = key.left(space);
    const bool article = language == QLatin1String("en") ? english.contains(first)
        : language == QLatin1String("fr")                ? french.contains(first)
        : language == QLatin1String("ca")                ? catalan.contains(first)
        : language.isEmpty() || language == QLatin1String("es")
        ? spanish.contains(first) || (language.isEmpty() && first == QLatin1String("the"))
        : false;
    return article ? key.mid(space + 1) : key;
}

QString moveTrailingArticle(const QString &title)
{
    static const QRegularExpression re(
        QStringLiteral("^(.+), (el|la|los|las|un|una|unos|unas|the|a|an|le|les)$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(title.trimmed());
    if (!m.hasMatch())
        return title;
    QString article = m.captured(2);
    article = article.toLower();
    article[0] = article[0].toUpper();
    if (m.captured(1) == m.captured(1).toUpper() && m.captured(1) != m.captured(1).toLower())
        article = article.toUpper();
    return article + QLatin1Char(' ') + m.captured(1);
}

QString stripHtml(const QString &html)
{
    QString out = html;
    static const QRegularExpression blocks(QStringLiteral("<\\s*(br|/p|/div|/li)\\b[^>]*>"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tags(QStringLiteral("<[^>]*>"));
    out.replace(blocks, QStringLiteral("\n"));
    out.remove(tags);
    out.replace(QStringLiteral("&nbsp;"), QStringLiteral(" "));
    out.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
    out.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
    out.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
    out.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
    out.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
    static const QRegularExpression spaces(QStringLiteral("[ \\t\\x{00A0}]+"));
    static const QRegularExpression lines(QStringLiteral("\\s*\\n\\s*"));
    out.replace(spaces, QStringLiteral(" "));
    out.replace(lines, QStringLiteral("\n"));
    return out.trimmed();
}

} // namespace libros
