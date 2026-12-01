// FictionBook: un XML con los metadatos al principio y las imágenes, en base64, al final.

#include "Readers.hpp"

#include "SafeXml.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QXmlStreamReader>

#include <cmath>

namespace libros::formats {

namespace {

constexpr qint64 maxFile = 64 * 1024 * 1024;
constexpr qint64 maxDescription = 4 * 1024 * 1024; // la descripción va al principio

// Un XML cuya primera etiqueta es FictionBook; puede llevar marca de orden de octetos y ser UTF-16.
bool isFb2(const QByteArray &head)
{
    if (head.startsWith("\xFF\xFE") || head.startsWith("\xFE\xFF"))
        return QByteArray(head).replace('\0', QByteArray()).contains("FictionBook");
    return head.contains("<FictionBook") || head.contains("<fb:FictionBook");
}

QString text(SafeXml &xml) { return xml.elementText().simplified(); }

Contributor person(SafeXml &xml, Role role)
{
    QString first, middle, last, nick;
    while (xml.readNextStartElement()) {
        const QString name = xml.localName();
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
    int version() const override { return 3; }
    bool extractsMetadata() const override { return true; }
    bool matchesSignature(const QByteArray &head) const override { return isFb2(head); }

    ReadResult read(QIODevice &device) const override
    {
        ReadResult result;
        BookMetadata &m = result.metadata;
        // Solo el principio: se para al acabar la descripción.
        const QByteArray head = device.read(maxDescription);
        SafeXml xml(decodeXml(head, device.size() > head.size()));
        bool described = false;
        while (!xml.atEnd() && !described) {
            xml.readNext();
            if (xml.isEndElement() && xml.localName() == QLatin1String("description"))
                described = true;
            if (!xml.isStartElement())
                continue;
            if (xml.localName() == QLatin1String("title-info")) {
                titleInfo(xml, m);
            } else if (xml.localName() == QLatin1String("publish-info")) {
                while (xml.readNextStartElement()) {
                    const QString name = xml.localName();
                    const QString value = text(xml);
                    if (name == QLatin1String("publisher"))
                        m.publisher = value;
                    else if (name == QLatin1String("year") && m.date.isEmpty())
                        m.date = normalizeDate(value);
                    else if (name == QLatin1String("isbn"))
                        m.isbn = normalizeIsbn(value);
                }
            } else if (xml.localName() == QLatin1String("src-title-info")) {
                xml.skipCurrentElement(); // los datos del original del que se tradujo
            } else if (xml.localName() == QLatin1String("body")) {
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
        xml.setNamespaceProcessing(false);
        while (!xml.atEnd()) {
            xml.readNext();
            if (!xml.isStartElement() || xml.name() != QLatin1String("binary")
                || xml.attributes().value(QLatin1String("id")) != coverPath)
                continue;
            QByteArray data;
            while (!xml.atEnd() && xml.readNext() == QXmlStreamReader::Characters)
                data += xml.text().toLatin1();
            return QByteArray::fromBase64(data);
        }
        return {};
    }

private:
    // Los párrafos, separados: si no, se pegarían unos a otros.
    static QString annotation(SafeXml &xml)
    {
        QString out;
        for (int depth = 1; depth > 0 && !xml.atEnd();) {
            xml.readNext();
            if (xml.isStartElement() && ++depth > 200)
                xml.raiseError(QStringLiteral("está demasiado anidado"));
            else if (xml.isEndElement() && --depth > 0)
                out += QLatin1Char('\n');
            else if (xml.isCharacters() && out.size() < 64 * 1024)
                out += xml.text();
        }
        return stripHtml(out);
    }

    static void titleInfo(SafeXml &xml, BookMetadata &m)
    {
        while (xml.readNextStartElement()) {
            const QString name = xml.localName();
            if (name == QLatin1String("book-title")) {
                m.title = text(xml);
            } else if (name == QLatin1String("author") || name == QLatin1String("translator")) {
                const Contributor c = person(xml, name == QLatin1String("author") ? Role::Author : Role::Translator);
                if (!c.name.isEmpty())
                    m.contributors.append(c);
            } else if (name == QLatin1String("lang")) {
                m.language = normalizeLanguage(text(xml));
            } else if (name == QLatin1String("date")) {
                const QString value = xml.attribute("value");
                const QString written = text(xml);
                m.date = normalizeDate(value.isEmpty() ? written : value);
            } else if (name == QLatin1String("annotation")) {
                m.description = annotation(xml);
            } else if (name == QLatin1String("sequence")) {
                // Puede haber varias: vale la que lleva número, que la otra es la colección de la editorial.
                bool ok = false;
                const double number = xml.attribute("number").toDouble(&ok);
                const QString series = xml.attribute("name").simplified();
                if (!series.isEmpty() && (m.series.isEmpty() || (ok && !m.seriesIndex))) {
                    m.series = series;
                    m.seriesIndex = ok && std::isfinite(number) ? std::optional(number) : std::nullopt;
                }
                xml.skipCurrentElement();
            } else if (name == QLatin1String("coverpage")) {
                while (xml.readNextStartElement()) {
                    const QString href = xml.attribute("href"); // l:href, xlink:href... el prefijo varía
                    if (href.startsWith(QLatin1Char('#')))
                        m.coverPath = href.mid(1);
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
