#include "libros/Values.hpp"

#include "libros/Text.hpp"

#include <QDate>
#include <QLocale>
#include <QDateTime>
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
    // «ISBN9780306406157», «ISBN-13: 978…»: el 13 no es del número.
    static const QRegularExpression label(QStringLiteral("ISBN(?:[\\s\\-\\x{2010}-\\x{2015}]?1[03](?![0-9]))?"));
    s.replace(label, QStringLiteral(" : "));
    // Los grupos de cifras, separados por espacios o guiones; pegado a una letra no es un grupo, que los
    // identificadores al azar (UUID) están llenos de cifras.
    static const QRegularExpression group(QStringLiteral("(?<![0-9A-Z])[0-9]+X?(?![0-9A-Z])"));
    static const QRegularExpression joint(QStringLiteral("^[\\s\\-\\x{2010}-\\x{2015}]{1,2}$"));
    struct Piece {
        QString digits;
        bool joined; // ¿solo lo separa un guion o un espacio del anterior?
    };
    QList<Piece> pieces;
    qsizetype end = 0;
    auto it = group.globalMatch(s);
    while (it.hasNext() && pieces.size() < 200) {
        const auto m = it.next();
        pieces.append({ m.captured(), !pieces.isEmpty() && joint.matchView(QStringView(s).mid(end, m.capturedStart() - end)).hasMatch() });
        end = m.capturedEnd();
    }
    for (const int length : { 13, 10 }) {
        for (qsizetype i = 0; i < pieces.size(); ++i) {
            QString number;
            for (qsizetype j = i; j < pieces.size() && (j == i || pieces[j].joined) && number.size() < length; ++j) {
                number += pieces[j].digits;
                if (number.size() != length || (number.contains(QLatin1Char('X')) && number.indexOf(QLatin1Char('X')) != 9))
                    continue;
                if (length == 13 && (number.startsWith(QLatin1String("978")) || number.startsWith(QLatin1String("979"))) && !number.contains(QLatin1Char('X')) && validIsbn13(number))
                    return number;
                if (length == 10 && validIsbn10(number) && number != QLatin1String("0000000000"))
                    return isbn10to13(number);
            }
        }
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
    static const int lastYear = QDate::currentDate().year() + 1; // se llama para cada libro
    // Con hora y zona, el día es el de aquí: Calibre guarda la medianoche de aquí en la hora de Greenwich,
    // y cortando el texto saldría el día de antes. La medianoche de Greenwich es que no hay hora.
    static const QRegularExpression withTime(
        QStringLiteral("^\\s*(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}:\\d{2}(?::\\d{2})?)(?:\\.\\d+)?\\s*(Z|[+-]\\d{2}:?\\d{2})\\s*$"));
    if (const auto m = withTime.match(text); m.hasMatch() && !m.captured(2).startsWith(QLatin1String("00:00"))) {
        QString time = m.captured(2);
        if (time.size() == 5)
            time += QStringLiteral(":00");
        QString zone = m.captured(3);
        if (zone.size() == 5)
            zone.insert(3, QLatin1Char(':'));
        const QDateTime when = QDateTime::fromString(m.captured(1) + QLatin1Char('T') + time + zone, Qt::ISODate).toLocalTime();
        if (when.isValid() && when.date().year() > 101 && when.date().year() <= lastYear)
            return when.date().toString(Qt::ISODate);
    }
    // «20010503».
    static const QRegularExpression compact(QStringLiteral("^\\s*(1[4-9]\\d{2}|20\\d{2})(0[1-9]|1[0-2])([0-3]\\d)\\s*$"));
    if (const auto m = compact.match(text);
        m.hasMatch() && QDate::isValid(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt()))
        return QStringLiteral("%1-%2-%3").arg(m.captured(1), m.captured(2), m.captured(3));
    static const QRegularExpression re(QStringLiteral("^\\s*(\\d{4})(?!\\d)(?:-(\\d{1,2})(?!\\d)(?:-(\\d{1,2})(?!\\d))?)?"));
    const auto m = re.match(text);
    if (!m.hasMatch())
        return {};
    const int year = m.captured(1).toInt();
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

QString plainNumber(double value) { return QString::number(value, 'f', QLocale::FloatingPointShortest); }

} // namespace libros
