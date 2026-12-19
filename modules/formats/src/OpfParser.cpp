#include "OpfParser.hpp"

#include "SafeXml.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace libros::formats {

namespace {

constexpr qsizetype maxCreators = 200;
constexpr qsizetype maxTags = 200;
constexpr qsizetype maxRefinements = 2000;
constexpr qsizetype maxItems = 20'000;

struct Item {
    QString id;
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

// Los códigos MARC, y las palabras enteras que ponen algunos programas.
QString roleCode(const QString &written)
{
    const QString c = written.trimmed().toLower();
    if (c.isEmpty() || c.startsWith(QLatin1String("aut")))
        return QStringLiteral("aut");
    if (c == QLatin1String("trl") || c.startsWith(QLatin1String("transl")) || c.startsWith(QLatin1String("traduc")))
        return QStringLiteral("trl");
    if (c == QLatin1String("ill") || c.startsWith(QLatin1String("illus")) || c.startsWith(QLatin1String("ilus")))
        return QStringLiteral("ill");
    return {}; // editor literario, director de la colección, conversión del epub...
}

Role roleFrom(const QString &code)
{
    return code == QLatin1String("trl") ? Role::Translator : code == QLatin1String("ill") ? Role::Illustrator : Role::Author;
}

std::optional<double> toIndex(const QString &s)
{
    bool ok = false;
    const double value = QString(s).replace(QLatin1Char(','), QLatin1Char('.')).trimmed().toDouble(&ok);
    return ok && std::isfinite(value) ? std::optional(value) : std::nullopt;
}

// Un ISBN, si dice que lo es o no puede ser otra cosa: un número de diez cifras puede ser cualquiera.
QString isbnFrom(const QString &value, const QString &scheme)
{
    const bool labelled = scheme.contains(QLatin1String("isbn"), Qt::CaseInsensitive)
        || value.contains(QLatin1String("isbn"), Qt::CaseInsensitive);
    if (!labelled && !scheme.isEmpty())
        return {};
    const QString isbn = normalizeIsbn(value);
    static const QRegularExpression long_(QStringLiteral("97[89]"));
    const bool clear = value.contains(QLatin1Char('-')) || long_.match(value).hasMatch();
    return labelled || clear ? isbn : QString();
}

// Los autores que hay en un solo texto: «Uno & Dos». Las entidades, antes: llevan «;».
QStringList splitNames(const QString &text)
{
    static const QRegularExpression separators(QStringLiteral("\\s*[&;]\\s*"));
    return decodeEntities(decodeEntities(text)).split(separators, Qt::SkipEmptyParts);
}

// Cuánto se parece un nombre de imagen al de una portada. Cero, nada.
int coverScore(const Item &item)
{
    const QString name = item.href.section(QLatin1Char('/'), -1).section(QLatin1Char('.'), 0, -2).toLower();
    const QString id = item.id.toLower();
    for (const char *no : { "back", "contra", "thumb", "rear" }) {
        if (name.contains(QLatin1String(no)) || id.contains(QLatin1String(no)))
            return 0;
    }
    if (name == QLatin1String("cover") || name == QLatin1String("portada") || name == QLatin1String("cubierta"))
        return 4;
    if (id == QLatin1String("cover") || id == QLatin1String("cover-image") || id == QLatin1String("coverimage"))
        return 3;
    if (id.startsWith(QLatin1String("cover")) || name.startsWith(QLatin1String("cover")) || name.startsWith(QLatin1String("portada")))
        return 2;
    return name.contains(QLatin1String("cover")) || name.contains(QLatin1String("portada")) ? 1 : 0;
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
    SafeXml xml(decodeXml(data));

    QList<Item> items;
    QList<Creator> creators;
    QList<Refinement> refinements;
    QHash<QString, QString> titles; // id → texto
    QString firstTitle;
    QString coverId;
    QString guideCover;
    DateChoice date;
    // Las colecciones de epub 3 a las que pertenece, y la serie que dice Calibre.
    struct Group {
        QString id, name, type;
        std::optional<double> position;
    };
    QList<Group> groups;
    QString calibreSeries;
    std::optional<double> calibreIndex;

    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement())
            continue;
        const QString name = xml.localName().toLower();
        const auto attribute = [&](const char *key) { return xml.attribute(key); };
        const auto text = [&] { return xml.elementText().simplified(); };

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
            if (!c.name.isEmpty() && creators.size() < maxCreators)
                creators.append(c);
        } else if (name == QLatin1String("language")) {
            const QString language = normalizeLanguage(text());
            if (m.language.isEmpty())
                m.language = language;
        } else if (name == QLatin1String("identifier")) {
            const QString scheme = attribute("scheme");
            const QString isbn = isbnFrom(text(), scheme);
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
            const QString description = xml.elementText();
            if (m.description.isEmpty())
                m.description = stripHtml(description);
        } else if (name == QLatin1String("subject")) {
            const QStringList parts = text().split(QLatin1Char(','), Qt::SkipEmptyParts);
            for (const QString &part : parts) {
                const QString tag = part.trimmed();
                if (!tag.isEmpty() && m.tags.size() < maxTags && !m.tags.contains(tag, Qt::CaseInsensitive))
                    m.tags << tag;
            }
        } else if (name == QLatin1String("meta")) {
            const QString metaName = attribute("name").toLower();
            const QString property = attribute("property").toLower();
            const QString content = attribute("content").trimmed();
            if (metaName == QLatin1String("cover")) {
                coverId = content;
            } else if (metaName == QLatin1String("calibre:series")) {
                calibreSeries = content.simplified();
            } else if (metaName == QLatin1String("calibre:series_index")) {
                calibreIndex = toIndex(content);
            } else if (metaName == QLatin1String("calibre:rating")) {
                if (const auto rating = toIndex(content); rating && *rating > 0 && *rating <= 10)
                    m.rating = int(*rating);
            } else if (!property.isEmpty()) {
                const QString refines = attribute("refines");
                const QString id = attribute("id");
                const QString value = text();
                if (property == QLatin1String("belongs-to-collection") && !value.isEmpty() && groups.size() < 20)
                    groups.append({ id, value, {}, {} });
                if (!refines.isEmpty() && refinements.size() < maxRefinements)
                    refinements.append({ refines.mid(refines.startsWith(QLatin1Char('#')) ? 1 : 0), property, value });
            }
        } else if (name == QLatin1String("item")) {
            Item item;
            item.id = attribute("id");
            item.href = attribute("href");
            item.mediaType = attribute("media-type").toLower();
            item.cover = attribute("properties").contains(QLatin1String("cover-image"));
            if (items.size() < maxItems)
                items.append(item);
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
        for (Group &g : groups) {
            if (g.id.isEmpty() || g.id != r.target)
                continue;
            if (r.property == QLatin1String("group-position"))
                g.position = toIndex(r.value);
            else if (r.property == QLatin1String("collection-type"))
                g.type = r.value.toLower();
        }
    }
    // Lo que dice Calibre, que lo ha revisado alguien; si no, la que es una serie, y no la colección de
    // la editorial.
    if (!calibreSeries.isEmpty()) {
        m.series = calibreSeries;
        m.seriesIndex = calibreIndex;
    } else if (!groups.isEmpty()) {
        auto best = std::find_if(groups.cbegin(), groups.cend(), [](const Group &g) { return g.type == QLatin1String("series"); });
        if (best == groups.cend())
            best = std::find_if(groups.cbegin(), groups.cend(), [](const Group &g) { return g.type != QLatin1String("set"); });
        if (best == groups.cend())
            best = groups.cbegin();
        m.series = best->name;
        m.seriesIndex = best->position;
    }

    m.title = mainTitle;
    for (const Creator &c : std::as_const(creators)) {
        const QString code = roleCode(c.role);
        if (code.isEmpty())
            continue;
        // «Uno & Dos» en un solo dc:creator son dos autores.
        const QStringList names = splitNames(c.name);
        for (const QString &n : names) {
            if (m.contributors.size() < maxCreators)
                m.contributors.append({ n.trimmed(), names.size() == 1 ? decodeEntities(c.fileAs) : QString(), roleFrom(code) });
        }
    }
    m.date = date.value;

    // La portada: la de epub 3, la que dice Calibre (por su nombre, o por su ruta, que es un error
    // corriente), la que se llame como una portada, la de la guía. En el orden en que están.
    const auto isImage = [](const Item &item) { return item.mediaType.startsWith(QLatin1String("image/")); };
    QString cover;
    int score = 0;
    const auto offer = [&](const Item &item, int newScore) {
        if (newScore > score && isImage(item)) {
            cover = item.href;
            score = newScore;
        }
    };
    for (const Item &item : std::as_const(items)) {
        if (item.cover)
            offer(item, 100);
        if (!coverId.isEmpty() && item.id == coverId)
            offer(item, 90);
        if (!coverId.isEmpty() && (item.href == coverId || item.href.endsWith(QLatin1Char('/') + coverId)
                                      || coverId.endsWith(QLatin1Char('/') + item.href)))
            offer(item, 80);
        offer(item, coverScore(item));
        if (!guideCover.isEmpty() && item.href == guideCover.section(QLatin1Char('#'), 0, 0))
            offer(item, 1);
    }
    m.coverPath = cover.section(QLatin1Char('#'), 0, 0);

    doc.complete = !xml.hasError();
    if (xml.hasError())
        doc.error = xml.errorString();
    return doc;
}

QString opfPathFromContainer(const QByteArray &data)
{
    SafeXml xml(decodeXml(data));
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement() || xml.localName().compare(QLatin1String("rootfile"), Qt::CaseInsensitive) != 0)
            continue;
        QString path = xml.attribute("full-path");
        path.replace(QLatin1Char('\\'), QLatin1Char('/'));
        while (path.startsWith(QLatin1Char('/')))
            path.remove(0, 1);
        if (!path.isEmpty())
            return path;
    }
    return {};
}

} // namespace libros::formats
