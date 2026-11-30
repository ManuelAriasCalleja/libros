// FictionBook: un XML con los metadatos al principio y las imágenes, en base64, al final.

#include "Readers.hpp"

#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QXmlStreamReader>

namespace libros::formats {

namespace {

constexpr qint64 maxFile = 256 * 1024 * 1024;

// Un XML cuya primera etiqueta es FictionBook; puede llevar marca de orden de octetos y ser UTF-16.
bool isFb2(const QByteArray &head)
{
    if (head.startsWith("\xFF\xFE") || head.startsWith("\xFE\xFF"))
        return QByteArray(head).replace('\0', QByteArray()).contains("FictionBook");
    return head.contains("<FictionBook") || head.contains("<fb:FictionBook");
}

QString text(QXmlStreamReader &xml)
{
    return xml.readElementText(QXmlStreamReader::IncludeChildElements).simplified();
}

Contributor person(QXmlStreamReader &xml, Role role)
{
    QString first, middle, last, nick;
    while (xml.readNextStartElement()) {
        const QString name = xml.name().toString();
        const QString value = text(xml);
        if (name == QLatin1String("first-name"))
            first = value;
        else if (name == QLatin1String("middle-name"))
            middle = value;
        else if (name == QLatin1String("last-name"))
            last = value;
        else if (name == QLatin1String("nickname"))
            nick = value;
    }
    const QString given = QString(first + QLatin1Char(' ') + middle).simplified();
    if (last.isEmpty() && given.isEmpty())
        return { nick, {}, role };
    return { QString(given + QLatin1Char(' ') + last).simplified(),
        last.isEmpty() || given.isEmpty() ? QString() : last + QStringLiteral(", ") + given, role };
}

class Fb2Reader : public FormatReader {
public:
    QString format() const override { return QStringLiteral("fb2"); }
    QStringList extensions() const override { return { QStringLiteral("fb2") }; }
    int version() const override { return 2; }
    bool extractsMetadata() const override { return true; }
    bool matchesSignature(const QByteArray &head) const override { return isFb2(head); }

    ReadResult read(QIODevice &device) const override
    {
        ReadResult result;
        BookMetadata &m = result.metadata;
        // Se lee del fichero según hace falta, y se para al acabar la descripción.
        QXmlStreamReader xml(&device);
        bool described = false;
        while (!xml.atEnd() && !described) {
            xml.readNext();
            if (xml.isEndElement() && xml.name() == QLatin1String("description"))
                described = true;
            if (!xml.isStartElement())
                continue;
            if (xml.name() == QLatin1String("title-info")) {
                titleInfo(xml, m);
            } else if (xml.name() == QLatin1String("publish-info")) {
                while (xml.readNextStartElement()) {
                    const QString name = xml.name().toString();
                    const QString value = text(xml);
                    if (name == QLatin1String("publisher"))
                        m.publisher = value;
                    else if (name == QLatin1String("year") && m.date.isEmpty())
                        m.date = normalizeDate(value);
                    else if (name == QLatin1String("isbn"))
                        m.isbn = normalizeIsbn(value);
                }
            } else if (xml.name() == QLatin1String("src-title-info")) {
                xml.skipCurrentElement(); // los datos del original del que se tradujo
            } else if (xml.name() == QLatin1String("body")) {
                described = true;
            }
        }
        if (xml.hasError()) {
            result.issue = IssueType::Corrupt;
            result.issueDetails = xml.errorString();
            result.readable = !m.title.isEmpty();
        }
        return result;
    }

    QByteArray cover(QIODevice &device, const QString &coverPath) const override
    {
        if (coverPath.isEmpty() || device.size() > maxFile)
            return {};
        QXmlStreamReader xml(&device);
        while (!xml.atEnd()) {
            xml.readNext();
            if (xml.isStartElement() && xml.name() == QLatin1String("binary")
                && xml.attributes().value(QLatin1String("id")) == coverPath)
                return QByteArray::fromBase64(xml.readElementText().toLatin1());
        }
        return {};
    }

private:
    static void titleInfo(QXmlStreamReader &xml, BookMetadata &m)
    {
        while (xml.readNextStartElement()) {
            const QString name = xml.name().toString();
            if (name == QLatin1String("book-title")) {
                m.title = text(xml);
            } else if (name == QLatin1String("author") || name == QLatin1String("translator")) {
                const Contributor c = person(xml, name == QLatin1String("author") ? Role::Author : Role::Translator);
                if (!c.name.isEmpty())
                    m.contributors.append(c);
            } else if (name == QLatin1String("lang")) {
                m.language = normalizeLanguage(text(xml));
            } else if (name == QLatin1String("date")) {
                const QString value = xml.attributes().value(QLatin1String("value")).toString();
                const QString written = text(xml);
                m.date = normalizeDate(value.isEmpty() ? written : value);
            } else if (name == QLatin1String("annotation")) {
                m.description = stripHtml(xml.readElementText(QXmlStreamReader::IncludeChildElements));
            } else if (name == QLatin1String("sequence")) {
                m.series = xml.attributes().value(QLatin1String("name")).toString().simplified();
                bool ok = false;
                const double number = xml.attributes().value(QLatin1String("number")).toDouble(&ok);
                if (ok)
                    m.seriesIndex = number;
                xml.skipCurrentElement();
            } else if (name == QLatin1String("coverpage")) {
                while (xml.readNextStartElement()) {
                    // l:href, xlink:href... el prefijo varía.
                    const QXmlStreamAttributes attributes = xml.attributes();
                    for (const QXmlStreamAttribute &a : attributes) {
                        if (a.name() == QLatin1String("href") && a.value().startsWith(QLatin1Char('#')))
                            m.coverPath = a.value().mid(1).toString();
                    }
                    xml.skipCurrentElement();
                }
            } else {
                // El género es un código («sf_fantasy»), no una etiqueta para leer.
                xml.skipCurrentElement();
            }
        }
    }
};

} // namespace

std::unique_ptr<FormatReader> makeFb2Reader() { return std::make_unique<Fb2Reader>(); }

} // namespace libros::formats
