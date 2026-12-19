#include "SafeXml.hpp"

#include "libros/Text.hpp"

#include <QRegularExpression>
#include <QStringDecoder>

namespace libros::formats {

namespace {

constexpr int maxDepth = 2000;
constexpr int maxAttributes = 500;

// Las codificaciones de un octeto que se usan en los libros, de 0x80 en adelante. Qt solo las conoce si
// lleva ICU, y en Windows no lo lleva.
constexpr char16_t windows1251[128] { 0x0402, 0x0403, 0x201A, 0x0453, 0x201E, 0x2026, 0x2020, 0x2021, 0x20AC, 0x2030,
    0x0409, 0x2039, 0x040A, 0x040C, 0x040B, 0x040F, 0x0452, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0xFFFD, 0x2122, 0x0459, 0x203A, 0x045A, 0x045C, 0x045B, 0x045F, 0x00A0, 0x040E, 0x045E, 0x0408, 0x00A4, 0x0490,
    0x00A6, 0x00A7, 0x0401, 0x00A9, 0x0404, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x0407, 0x00B0, 0x00B1, 0x0406, 0x0456,
    0x0491, 0x00B5, 0x00B6, 0x00B7, 0x0451, 0x2116, 0x0454, 0x00BB, 0x0458, 0x0405, 0x0455, 0x0457, 0x0410, 0x0411,
    0x0412, 0x0413, 0x0414, 0x0415, 0x0416, 0x0417, 0x0418, 0x0419, 0x041A, 0x041B, 0x041C, 0x041D, 0x041E, 0x041F,
    0x0420, 0x0421, 0x0422, 0x0423, 0x0424, 0x0425, 0x0426, 0x0427, 0x0428, 0x0429, 0x042A, 0x042B, 0x042C, 0x042D,
    0x042E, 0x042F, 0x0430, 0x0431, 0x0432, 0x0433, 0x0434, 0x0435, 0x0436, 0x0437, 0x0438, 0x0439, 0x043A, 0x043B,
    0x043C, 0x043D, 0x043E, 0x043F, 0x0440, 0x0441, 0x0442, 0x0443, 0x0444, 0x0445, 0x0446, 0x0447, 0x0448, 0x0449,
    0x044A, 0x044B, 0x044C, 0x044D, 0x044E, 0x044F };
constexpr char16_t koi8r[128] { 0x2500, 0x2502, 0x250C, 0x2510, 0x2514, 0x2518, 0x251C, 0x2524, 0x252C, 0x2534, 0x253C,
    0x2580, 0x2584, 0x2588, 0x258C, 0x2590, 0x2591, 0x2592, 0x2593, 0x2320, 0x25A0, 0x2219, 0x221A, 0x2248, 0x2264,
    0x2265, 0x00A0, 0x2321, 0x00B0, 0x00B2, 0x00B7, 0x00F7, 0x2550, 0x2551, 0x2552, 0x0451, 0x2553, 0x2554, 0x2555,
    0x2556, 0x2557, 0x2558, 0x2559, 0x255A, 0x255B, 0x255C, 0x255D, 0x255E, 0x255F, 0x2560, 0x2561, 0x0401, 0x2562,
    0x2563, 0x2564, 0x2565, 0x2566, 0x2567, 0x2568, 0x2569, 0x256A, 0x256B, 0x256C, 0x00A9, 0x044E, 0x0430, 0x0431,
    0x0446, 0x0434, 0x0435, 0x0444, 0x0433, 0x0445, 0x0438, 0x0439, 0x043A, 0x043B, 0x043C, 0x043D, 0x043E, 0x043F,
    0x044F, 0x0440, 0x0441, 0x0442, 0x0443, 0x0436, 0x0432, 0x044C, 0x044B, 0x0437, 0x0448, 0x044D, 0x0449, 0x0447,
    0x044A, 0x042E, 0x0410, 0x0411, 0x0426, 0x0414, 0x0415, 0x0424, 0x0413, 0x0425, 0x0418, 0x0419, 0x041A, 0x041B,
    0x041C, 0x041D, 0x041E, 0x041F, 0x042F, 0x0420, 0x0421, 0x0422, 0x0423, 0x0416, 0x0412, 0x042C, 0x042B, 0x0417,
    0x0428, 0x042D, 0x0429, 0x0427, 0x042A };
constexpr char16_t windows1252[32] { 0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
    0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC,
    0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };

QString oneByte(const QByteArray &data, const char16_t *table, int size)
{
    QString s(data.size(), Qt::Uninitialized);
    for (qsizetype i = 0; i < data.size(); ++i) {
        const auto byte = static_cast<uchar>(data[i]);
        s[i] = byte >= 0x80 && byte < 0x80 + size ? QChar(table[byte - 0x80]) : QChar(byte);
    }
    return s;
}

// Cuántos atributos tiene, como mucho, un elemento.
bool hasTooManyAttributes(const QString &text)
{
    int count = 0;
    bool inside = false;
    QChar quote;
    for (const QChar c : text) {
        if (!inside) {
            if (c == QLatin1Char('<')) {
                inside = true;
                count = 0;
            }
        } else if (!quote.isNull()) {
            if (c == quote)
                quote = QChar();
        } else if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            quote = c;
        } else if (c == QLatin1Char('>')) {
            inside = false;
        } else if (c == QLatin1Char('=') && ++count > maxAttributes) {
            return true;
        }
    }
    return false;
}

} // namespace

QString decodeXml(const QByteArray &data, bool partial)
{
    QByteArray bytes = data;
    if (partial) // que no quede una letra a medias
        while (!bytes.isEmpty() && static_cast<uchar>(bytes.back()) >= 0x80)
            bytes.chop(1);
    QString text;
    const bool utf16 = bytes.startsWith("\xFF\xFE") || bytes.startsWith("\xFE\xFF")
        || (bytes.size() > 3 && (bytes.startsWith(QByteArray("<\0", 2)) || bytes.startsWith(QByteArray("\0<", 2))));
    if (utf16) {
        const bool big = bytes.startsWith("\xFE\xFF") || bytes.startsWith('\0');
        text = QStringDecoder(big ? QStringDecoder::Utf16BE : QStringDecoder::Utf16LE, QStringDecoder::Flag::Stateless)(
            bytes.left(bytes.size() & ~qsizetype(1)));
    } else {
        static const QRegularExpression declared(
            QStringLiteral("<\\?xml[^>]{0,200}encoding\\s*=\\s*[\"']([A-Za-z0-9._-]+)"), QRegularExpression::CaseInsensitiveOption);
        const QString encoding = declared.match(QString::fromLatin1(bytes.left(400))).captured(1).toLower();
        const bool russian = encoding.contains(QLatin1String("1251")) || encoding.startsWith(QLatin1String("koi8"));
        QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
        const QString asUtf8 = utf8(bytes);
        if (russian)
            text = oneByte(bytes, encoding.contains(QLatin1String("1251")) ? windows1251 : koi8r, 128);
        else if (!utf8.hasError())
            text = asUtf8; // también si dice otra cosa: una letra con tilde en otra codificación no es UTF-8 válido
        else if (QStringDecoder other(encoding.toLatin1().constData());
                 other.isValid() && !encoding.startsWith(QLatin1String("utf")) && !encoding.isEmpty())
            text = other(bytes);
        else
            text = oneByte(bytes, windows1252, 32);
    }
    // Lo que sobra delante: marcas de orden de octetos, saltos de línea.
    qsizetype start = 0;
    while (start < text.size() && (text[start] == QChar(0xFEFF) || text[start].isSpace()))
        ++start;
    text.remove(0, start);
    // Qt solo admite la versión 1.0; y lo que diga de la codificación ya no importa.
    if (text.startsWith(QLatin1String("<?xml"))) {
        const qsizetype end = text.indexOf(QLatin1String("?>"));
        if (end > 0)
            text.remove(0, end + 2);
    }
    // Un «&» suelto, que tendría que ser «&amp;».
    static const QRegularExpression loose(QStringLiteral("&(?!#?[A-Za-z0-9]{1,31};)"));
    text.replace(loose, QStringLiteral("&amp;"));
    // Los de control no pueden estar en un XML.
    text.removeIf([](QChar c) {
        return (c.unicode() < 0x20 && c != QLatin1Char('\t') && c != QLatin1Char('\n') && c != QLatin1Char('\r')) || c.unicode() >= 0xFFFE;
    });
    return text;
}

class SafeXml::Entities : public QXmlStreamEntityResolver {
public:
    QString resolveUndeclaredEntity(const QString &name) override
    {
        const QString entity = QLatin1Char('&') + name + QLatin1Char(';');
        const QString text = decodeEntities(entity);
        return text == entity ? QStringLiteral(" ") : text;
    }
};

QXmlStreamEntityResolver *SafeXml::entities()
{
    static Entities all; // no guarda nada: vale para todos los hilos
    return &all;
}

SafeXml::SafeXml(const QString &text)
    : QXmlStreamReader(text)
{
    setNamespaceProcessing(false);
    setEntityResolver(entities());
    if (hasTooManyAttributes(text))
        raiseError(QStringLiteral("el contenido es desmesurado"));
}

QString SafeXml::localName() const
{
    const QStringView all = qualifiedName();
    return all.mid(all.lastIndexOf(QLatin1Char(':')) + 1).toString();
}

QString SafeXml::attribute(const char *name) const
{
    const QXmlStreamAttributes all = attributes();
    for (const QXmlStreamAttribute &a : all) {
        const QStringView qualified = a.qualifiedName();
        if (qualified.mid(qualified.lastIndexOf(QLatin1Char(':')) + 1).compare(QLatin1String(name), Qt::CaseInsensitive) == 0)
            return a.value().toString();
    }
    return {};
}

QString SafeXml::elementText(qsizetype maximum)
{
    QString out;
    for (int depth = 1; depth > 0 && !atEnd();) {
        switch (readNext()) {
        case StartElement:
            if (++depth > maxDepth)
                raiseError(QStringLiteral("está demasiado anidado"));
            break;
        case EndElement:
            --depth;
            break;
        case Characters:
        case EntityReference:
            if (out.size() < maximum)
                out += text().left(maximum - out.size());
            break;
        default:
            break;
        }
    }
    return out;
}

} // namespace libros::formats
