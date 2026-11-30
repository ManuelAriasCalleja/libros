#include "libros/Values.hpp"

#include "libros/Text.hpp"

#include <QDate>
#include <QHash>
#include <QRegularExpression>

namespace libros {

namespace {

bool validIsbn13(const QString &s)
{
    int sum = 0;
    for (int i = 0; i < 13; ++i)
        sum += (s[i].unicode() - u'0') * (i % 2 ? 3 : 1);
    return sum % 10 == 0;
}

bool validIsbn10(const QString &s)
{
    int sum = 0;
    for (int i = 0; i < 10; ++i) {
        const int value = s[i] == QLatin1Char('X') ? 10 : s[i].unicode() - u'0';
        sum += value * (10 - i);
    }
    return sum % 11 == 0;
}

QString isbn10to13(const QString &s)
{
    QString out = QStringLiteral("978") + s.left(9);
    int sum = 0;
    for (int i = 0; i < 12; ++i)
        sum += (out[i].unicode() - u'0') * (i % 2 ? 3 : 1);
    return out + QChar(ushort(u'0' + (10 - sum % 10) % 10));
}

} // namespace

QString normalizeIsbn(const QString &text)
{
    QString s = text.toUpper();
    static const QRegularExpression junk(QStringLiteral("[\\s\\-\\x{2010}-\\x{2015}]"));
    s.remove(junk);
    // Las cifras van seguidas una vez quitados los guiones; el resto («URN:ISBN:») sobra.
    static const QRegularExpression candidate(QStringLiteral("(?<![0-9])(97[89][0-9]{10}|[0-9]{9}[0-9X])(?![0-9])"));
    auto it = candidate.globalMatch(s);
    while (it.hasNext()) {
        const QString c = it.next().captured(1);
        if (c.size() == 13 && validIsbn13(c))
            return c;
        if (c.size() == 10 && validIsbn10(c) && c != QLatin1String("0000000000"))
            return isbn10to13(c);
    }
    return {};
}

QString normalizeLanguage(const QString &text)
{
    static const QHash<QString, QString> names {
        { QStringLiteral("spa"), QStringLiteral("es") }, { QStringLiteral("cas"), QStringLiteral("es") },
        { QStringLiteral("esp"), QStringLiteral("es") }, { QStringLiteral("spanish"), QStringLiteral("es") },
        { QStringLiteral("espanol"), QStringLiteral("es") }, { QStringLiteral("castellano"), QStringLiteral("es") },
        { QStringLiteral("eng"), QStringLiteral("en") }, { QStringLiteral("english"), QStringLiteral("en") },
        { QStringLiteral("ingles"), QStringLiteral("en") }, { QStringLiteral("cat"), QStringLiteral("ca") },
        { QStringLiteral("catala"), QStringLiteral("ca") }, { QStringLiteral("catalan"), QStringLiteral("ca") },
        { QStringLiteral("fra"), QStringLiteral("fr") }, { QStringLiteral("fre"), QStringLiteral("fr") },
        { QStringLiteral("french"), QStringLiteral("fr") }, { QStringLiteral("deu"), QStringLiteral("de") },
        { QStringLiteral("ger"), QStringLiteral("de") }, { QStringLiteral("german"), QStringLiteral("de") },
        { QStringLiteral("ita"), QStringLiteral("it") }, { QStringLiteral("por"), QStringLiteral("pt") },
        { QStringLiteral("glg"), QStringLiteral("gl") }, { QStringLiteral("eus"), QStringLiteral("eu") },
        { QStringLiteral("baq"), QStringLiteral("eu") }, { QStringLiteral("lat"), QStringLiteral("la") },
        { QStringLiteral("rus"), QStringLiteral("ru") }, { QStringLiteral("nld"), QStringLiteral("nl") },
        { QStringLiteral("und"), QString() }, { QStringLiteral("mul"), QString() },
        { QStringLiteral("zxx"), QString() }, { QStringLiteral("unknown"), QString() },
    };
    const QString key = fold(text);
    const QString first = key.section(QLatin1Char(' '), 0, 0);
    if (names.contains(first))
        return names.value(first);
    if (first.size() == 2 || first.size() == 3)
        return first;
    return {};
}

QString normalizeDate(const QString &text)
{
    static const QRegularExpression re(QStringLiteral("^\\s*(\\d{4})(?:-(\\d{1,2})(?:-(\\d{1,2}))?)?"));
    const auto m = re.match(text);
    if (!m.hasMatch())
        return {};
    const int year = m.captured(1).toInt();
    static const int lastYear = QDate::currentDate().year() + 1; // se llama para cada libro
    if (year <= 101 || year > lastYear)
        return {};
    QString out = m.captured(1);
    const int month = m.captured(2).toInt();
    if (month < 1 || month > 12)
        return out;
    out += QStringLiteral("-%1").arg(month, 2, 10, QLatin1Char('0'));
    const int day = m.captured(3).toInt();
    if (!QDate::isValid(year, month, day))
        return out;
    return out + QStringLiteral("-%1").arg(day, 2, 10, QLatin1Char('0'));
}

} // namespace libros
