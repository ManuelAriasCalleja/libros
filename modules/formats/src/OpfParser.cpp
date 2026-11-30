#include "OpfParser.hpp"

#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QXmlStreamReader>

namespace libros::formats {

namespace {

// Entidades de HTML que aparecen en OPF hechos a mano y que XML no define.
class EntityResolver : public QXmlStreamEntityResolver {
public:
    QString resolveUndeclaredEntity(const QString &name) override
    {
        static const QHash<QString, QChar> table {
            { QStringLiteral("nbsp"), QChar(0xA0) }, { QStringLiteral("aacute"), u'á' },
            { QStringLiteral("eacute"), u'é' }, { QStringLiteral("iacute"), u'í' },
            { QStringLiteral("oacute"), u'ó' }, { QStringLiteral("uacute"), u'ú' },
            { QStringLiteral("ntilde"), u'ñ' }, { QStringLiteral("uuml"), u'ü' },
            { QStringLiteral("Aacute"), u'Á' }, { QStringLiteral("Eacute"), u'É' },
            { QStringLiteral("Iacute"), u'Í' }, { QStringLiteral("Oacute"), u'Ó' },
            { QStringLiteral("Uacute"), u'Ú' }, { QStringLiteral("Ntilde"), u'Ñ' },
            { QStringLiteral("laquo"), u'«' }, { QStringLiteral("raquo"), u'»' },
            { QStringLiteral("iquest"), u'¿' }, { QStringLiteral("iexcl"), u'¡' },
            { QStringLiteral("ccedil"), u'ç' }, { QStringLiteral("agrave"), u'à' },
            { QStringLiteral("egrave"), u'è' }, { QStringLiteral("ograve"), u'ò' },
            { QStringLiteral("mdash"), u'—' }, { QStringLiteral("ndash"), u'–' },
            { QStringLiteral("hellip"), u'…' }, { QStringLiteral("ldquo"), u'“' },
            { QStringLiteral("rdquo"), u'”' }, { QStringLiteral("rsquo"), u'’' },
        };
        const auto it = table.constFind(name);
        return it == table.constEnd() ? QStringLiteral(" ") : QString(*it);
    }
};

struct Item {
    QString href;
    QString mediaType;
    bool cover = false;
};

struct Creator {
    QString name;
    QString fileAs;
    QString role;
    QString id;
};

// Metadatos de epub 3 que afinan a otro elemento: <meta refines="#autor" property="role">.
struct Refinement {
    QString target;
    QString property;
    QString value;
};

Role roleFrom(const QString &code)
{
    const QString c = code.trimmed().toLower();
    if (c == QLatin1String("trl"))
        return Role::Translator;
    if (c == QLatin1String("ill"))
        return Role::Illustrator;
    return Role::Author;
}

// Papeles MARC que no son de autoría: editor literario, director de la colección,
// conversión del epub...
bool ignoredRole(const QString &code)
{
    const QString c = code.trimmed().toLower();
    return !c.isEmpty() && c != QLatin1String("aut") && c != QLatin1String("trl") && c != QLatin1String("ill");
}

std::optional<double> toIndex(const QString &s)
{
    bool ok = false;
    const double value = QString(s).replace(QLatin1Char(','), QLatin1Char('.')).trimmed().toDouble(&ok);
    return ok ? std::optional(value) : std::nullopt;
}

// Calibre escribe <dc:date opf:event="publication">; si hay varias, esa es la buena.
struct DateChoice {
    QString value;
    int rank = -1;
    void offer(const QString &text, int newRank)
    {
        const QString date = normalizeDate(text);
        if (!date.isEmpty() && newRank > rank) {
            value = date;
            rank = newRank;
        }
    }
};

} // namespace

OpfDocument parseOpf(const QByteArray &data)
{
    OpfDocument doc;
    BookMetadata &m = doc.metadata;
    QXmlStreamReader xml(data);
    EntityResolver entities;
    xml.setEntityResolver(&entities);

    QHash<QString, Item> items;
    QList<Creator> creators;
    QList<Refinement> refinements;
    QHash<QString, QString> titles; // id → texto
    QString firstTitle;
    QString coverId;
    QString guideCover;
    QString collectionId;
    DateChoice date;

    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement())
            continue;
        const QString name = xml.name().toString().toLower();
        const QXmlStreamAttributes attributes = xml.attributes();
        // Los prefijos varían («opf:role», «role», espacios de nombres sin declarar).
        const auto attribute = [&](const char *key) {
            for (const QXmlStreamAttribute &a : attributes) {
                if (a.name().compare(QLatin1String(key), Qt::CaseInsensitive) == 0)
                    return a.value().toString();
            }
            return QString();
        };
        const auto text = [&] { return xml.readElementText(QXmlStreamReader::IncludeChildElements).simplified(); };

        if (name == QLatin1String("title")) {
            const QString id = attribute("id");
            const QString value = text();
            if (firstTitle.isEmpty())
                firstTitle = value;
            if (!id.isEmpty())
                titles.insert(id, value);
        } else if (name == QLatin1String("creator") || name == QLatin1String("contributor")) {
            Creator c;
            c.id = attribute("id");
            c.role = attribute("role");
            c.fileAs = attribute("file-as");
            if (c.role.isEmpty() && name == QLatin1String("contributor"))
                c.role = QStringLiteral("ctb");
            c.name = text();
            if (!c.name.isEmpty())
                creators.append(c);
        } else if (name == QLatin1String("language")) {
            const QString language = normalizeLanguage(text());
            if (m.language.isEmpty())
                m.language = language;
        } else if (name == QLatin1String("identifier")) {
            const QString isbn = normalizeIsbn(text());
            if (m.isbn.isEmpty())
                m.isbn = isbn;
        } else if (name == QLatin1String("publisher")) {
            if (m.publisher.isEmpty())
                m.publisher = text();
        } else if (name == QLatin1String("date")) {
            const QString event = attribute("event").toLower();
            const int rank = event == QLatin1String("publication") ? 2
                : event.isEmpty()                                  ? 1
                : event == QLatin1String("original-publication")   ? 3
                                                                   : 0;
            date.offer(text(), rank);
        } else if (name == QLatin1String("description")) {
            const QString description = xml.readElementText(QXmlStreamReader::IncludeChildElements);
            if (m.description.isEmpty())
                m.description = stripHtml(description);
        } else if (name == QLatin1String("subject")) {
            const QStringList parts = text().split(QLatin1Char(','), Qt::SkipEmptyParts);
            for (const QString &part : parts) {
                const QString tag = part.trimmed();
                if (!tag.isEmpty() && !m.tags.contains(tag, Qt::CaseInsensitive))
                    m.tags << tag;
            }
        } else if (name == QLatin1String("meta")) {
            const QString metaName = attribute("name").toLower();
            const QString property = attribute("property").toLower();
            const QString content = attribute("content").trimmed();
            if (metaName == QLatin1String("cover")) {
                coverId = content;
            } else if (metaName == QLatin1String("calibre:series")) {
                m.series = content;
            } else if (metaName == QLatin1String("calibre:series_index")) {
                m.seriesIndex = toIndex(content);
            } else if (metaName == QLatin1String("calibre:rating")) {
                if (const auto rating = toIndex(content); rating && *rating > 0 && *rating <= 10)
                    m.rating = int(*rating);
            } else if (!property.isEmpty()) {
                const QString refines = attribute("refines");
                const QString id = attribute("id");
                const QString value = text();
                if (property == QLatin1String("belongs-to-collection") && m.series.isEmpty()) {
                    m.series = value;
                    collectionId = id;
                }
                if (!refines.isEmpty())
                    refinements.append({ refines.mid(refines.startsWith(QLatin1Char('#')) ? 1 : 0), property, value });
            }
        } else if (name == QLatin1String("item")) {
            Item item;
            item.href = attribute("href");
            item.mediaType = attribute("media-type").toLower();
            item.cover = attribute("properties").contains(QLatin1String("cover-image"));
            items.insert(attribute("id"), item);
        } else if (name == QLatin1String("reference")) {
            if (attribute("type").compare(QLatin1String("cover"), Qt::CaseInsensitive) == 0)
                guideCover = attribute("href");
        }
    }

    // Afinaciones de epub 3.
    QString mainTitle = firstTitle;
    for (const Refinement &r : std::as_const(refinements)) {
        for (Creator &c : creators) {
            if (c.id.isEmpty() || c.id != r.target)
                continue;
            if (r.property == QLatin1String("role"))
                c.role = r.value;
            else if (r.property == QLatin1String("file-as") && c.fileAs.isEmpty())
                c.fileAs = r.value;
        }
        if (r.property == QLatin1String("title-type") && r.value == QLatin1String("main") && titles.contains(r.target))
            mainTitle = titles.value(r.target);
        if (!collectionId.isEmpty() && r.target == collectionId && r.property == QLatin1String("group-position"))
            m.seriesIndex = toIndex(r.value);
    }

    m.title = mainTitle;
    for (const Creator &c : std::as_const(creators)) {
        if (ignoredRole(c.role))
            continue;
        // «Uno & Dos» en un solo dc:creator son dos autores.
        const QStringList names = c.name.split(QRegularExpression(QStringLiteral("\\s*[&;]\\s*")), Qt::SkipEmptyParts);
        for (const QString &n : names)
            m.contributors.append({ n.trimmed(), names.size() == 1 ? c.fileAs : QString(), roleFrom(c.role) });
    }
    m.date = date.value;

    // La portada: la de epub 3, la que dice Calibre, la que se llame «cover», la de la guía.
    const auto isImage = [](const Item &item) { return item.mediaType.startsWith(QLatin1String("image/")); };
    QString cover;
    for (const Item &item : std::as_const(items)) {
        if (item.cover && isImage(item))
            cover = item.href;
    }
    if (cover.isEmpty() && items.contains(coverId) && isImage(items.value(coverId)))
        cover = items.value(coverId).href;
    if (cover.isEmpty()) {
        for (auto it = items.cbegin(); it != items.cend(); ++it) {
            if (isImage(*it)
                && (it.key().startsWith(QLatin1String("cover"), Qt::CaseInsensitive)
                    || it->href.contains(QLatin1String("cover"), Qt::CaseInsensitive)
                    || it->href.contains(QLatin1String("portada"), Qt::CaseInsensitive))) {
                cover = it->href;
                break;
            }
        }
    }
    m.coverPath = cover.section(QLatin1Char('#'), 0, 0);

    doc.complete = !xml.hasError();
    if (xml.hasError())
        doc.error = xml.errorString();
    return doc;
}

QString opfPathFromContainer(const QByteArray &data)
{
    QXmlStreamReader xml(data);
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement() || xml.name().compare(QLatin1String("rootfile"), Qt::CaseInsensitive) != 0)
            continue;
        const QString path = xml.attributes().value(QLatin1String("full-path")).toString();
        if (!path.isEmpty())
            return path;
    }
    return {};
}

} // namespace libros::formats
