// Mobipocket y Kindle (mobi, prc, azw, azw3): una base de datos de Palm cuyo primer registro
// lleva la cabecera MOBI y, detrás, los metadatos (EXTH).

#include "Readers.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QRegularExpression>
#include <QStringDecoder>
#include <QtEndian>

#include <algorithm>
#include <optional>
#include <stdexcept>

namespace libros::formats {

namespace {

constexpr qint64 maxHeader = 4 * 1024 * 1024;
constexpr qint64 maxImage = 32 * 1024 * 1024;
constexpr int maxExth = 5000;
constexpr qsizetype maxPeople = 200; // autores, y etiquetas

class MobiError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

quint16 u16(const QByteArray &d, qsizetype at)
{
    if (at < 0 || at + 2 > d.size())
        throw MobiError("la cabecera está truncada");
    return qFromBigEndian<quint16>(d.constData() + at);
}

quint32 u32(const QByteArray &d, qsizetype at)
{
    if (at < 0 || at + 4 > d.size())
        throw MobiError("la cabecera está truncada");
    return qFromBigEndian<quint32>(d.constData() + at);
}

// Los registros de la base de datos de Palm.
class PalmDatabase {
public:
    explicit PalmDatabase(QIODevice &device)
        : device_(device)
    {
        const QByteArray header = readAt(0, 78);
        const int count = u16(header, 76);
        const QByteArray list = readAt(78, qint64(count) * 8);
        offsets_.reserve(count);
        for (int i = 0; i < count; ++i)
            offsets_.append(u32(list, i * 8));
        if (offsets_.isEmpty())
            throw MobiError("no contiene nada");
    }

    int count() const { return int(offsets_.size()); }

    QByteArray record(int i, qint64 maximum) const
    {
        if (i < 0 || i >= count())
            throw MobiError("falta una parte del fichero");
        const qint64 start = offsets_[i];
        const qint64 end = i + 1 < count() ? qint64(offsets_[i + 1]) : device_.size();
        if (end <= start)
            throw MobiError("el índice está estropeado");
        return readAt(start, std::min(end - start, maximum));
    }

private:
    QByteArray readAt(qint64 offset, qint64 size) const
    {
        if (offset < 0 || size < 0 || offset > device_.size() || size > device_.size() - offset)
            throw MobiError("el fichero está truncado");
        if (!device_.seek(offset))
            throw MobiError("no se puede leer");
        QByteArray data = device_.read(size);
        if (data.size() != size)
            throw MobiError("no se puede leer");
        return data;
    }

    QIODevice &device_;
    QList<quint32> offsets_;
};

// La tabla de Windows-1252 entre 0x80 y 0x9F; lo demás es igual que en Latin-1.
QString fromWindows1252(const QByteArray &data)
{
    static const char16_t table[32] { 0x20AC, 0x81, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
        0x0160, 0x2039, 0x0152, 0x8D, 0x017D, 0x8F, 0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x9D, 0x017E, 0x0178 };
    QString s;
    s.reserve(data.size());
    for (const char c : data) {
        const auto byte = static_cast<uchar>(c);
        s += byte >= 0x80 && byte < 0xA0 ? QChar(table[byte - 0x80]) : QChar(byte);
    }
    return s;
}

struct MobiHeader {
    quint32 encoding = 1252;
    quint16 encryption = 0;
    quint32 firstImage = 0xFFFFFFFF;
    quint32 coverOffset = 0xFFFFFFFF;
    QString fullName;
    QList<std::pair<quint32, QByteArray>> exth;

    QString text(const QByteArray &data) const
    {
        if (encoding == 65001) {
            QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
            const QString s = utf8(data);
            if (!utf8.hasError())
                return s;
        }
        return fromWindows1252(data);
    }
};

std::optional<MobiHeader> parseHeader(const QByteArray &r)
{
    MobiHeader h;
    if (r.mid(16, 4) != "MOBI")
        return std::nullopt; // PalmDOC: solo texto, sin metadatos
    h.encryption = u16(r, 12);
    const quint32 length = u32(r, 20);
    h.encoding = u32(r, 28);
    const quint32 nameOffset = u32(r, 84);
    const quint32 nameLength = u32(r, 88);
    if (nameLength < 4096 && qint64(nameOffset) + nameLength <= r.size())
        h.fullName = h.text(r.mid(nameOffset, nameLength));
    h.firstImage = u32(r, 108);
    if (length >= 116 && (u32(r, 128) & 0x40)) {
        qsizetype at = 16 + qsizetype(length);
        if (r.mid(at, 4) == "EXTH") {
            const quint32 count = u32(r, at + 8);
            at += 12;
            for (quint32 i = 0; i < count && i < maxExth && at + 8 <= r.size(); ++i) {
                const quint32 type = u32(r, at);
                const quint32 size = u32(r, at + 4);
                if (size < 8 || at + qsizetype(size) > r.size())
                    break; // lo leído hasta aquí vale
                h.exth.append({ type, r.mid(at + 8, size - 8) });
                if (type == 201 && size == 12)
                    h.coverOffset = u32(r, at + 8);
                at += size;
            }
        }
    }
    return h;
}

// El idioma de la cabecera no es de fiar (hay programas que ponen siempre inglés): solo el EXTH.
class MobiReader : public FormatReader {
public:
    MobiReader(const char *format, QStringList extensions)
        : format_(QLatin1String(format))
        , extensions_(std::move(extensions))
    {
    }

    QString format() const override { return format_; }
    QStringList extensions() const override { return extensions_; }
    int version() const override { return 3; }
    bool extractsMetadata() const override { return true; }

    bool matchesSignature(const QByteArray &head) const override
    {
        return head.mid(60, 8) == "BOOKMOBI" || head.mid(60, 8) == "TEXtREAd";
    }

    ReadResult read(QIODevice &device) const override
    {
        ReadResult result;
        try {
            const PalmDatabase database(device);
            const std::optional<MobiHeader> header = parseHeader(database.record(0, maxHeader));
            if (!header)
                return result; // se cataloga por el nombre
            fill(result.metadata, *header, database.count());
            if (header->encryption != 0)
                result.issue = IssueType::Protected;
        } catch (const MobiError &e) {
            result.metadata = {};
            result.readable = false;
            result.issue = IssueType::Corrupt;
            result.issueDetails = QString::fromUtf8(e.what());
        }
        return result;
    }

    QByteArray cover(QIODevice &device, const QString &coverPath) const override
    {
        bool ok = false;
        const int record = coverPath.toInt(&ok);
        if (!ok)
            return {};
        try {
            return PalmDatabase(device).record(record, maxImage);
        } catch (const MobiError &) {
            return {};
        }
    }

private:
    static void fill(BookMetadata &m, const MobiHeader &h, int records)
    {
        QString updatedTitle;
        for (const auto &[type, data] : h.exth) {
            const QString text = h.text(data).simplified();
            switch (type) {
            case 100: {
                static const QRegularExpression separators(QStringLiteral("\\s*[&;]\\s*"));
                // Las entidades de HTML, antes de partir: llevan «;».
                const QStringList names = decodeEntities(text).split(separators, Qt::SkipEmptyParts);
                for (const QString &name : names) {
                    if (m.contributors.size() < maxPeople)
                        m.contributors.append({ name, {}, Role::Author });
                }
                break;
            }
            case 101:
                m.publisher = text;
                break;
            case 103:
                m.description = stripHtml(h.text(data));
                break;
            case 104:
                m.isbn = normalizeIsbn(text);
                break;
            case 105: {
                static const QRegularExpression commas(QStringLiteral("\\s*[,;]\\s*"));
                const QStringList tags = text.split(commas, Qt::SkipEmptyParts);
                for (const QString &tag : tags) {
                    if (m.tags.size() < maxPeople && !m.tags.contains(tag, Qt::CaseInsensitive))
                        m.tags << tag;
                }
                break;
            }
            case 106:
                m.date = normalizeDate(text);
                break;
            case 503:
                updatedTitle = text;
                break;
            case 524:
                m.language = normalizeLanguage(text);
                break;
            default:
                break;
            }
        }
        m.title = cleanTitle(updatedTitle.isEmpty() ? h.fullName.simplified() : updatedTitle, m);
        if (h.coverOffset != 0xFFFFFFFF && h.firstImage != 0xFFFFFFFF) {
            const quint64 record = quint64(h.firstImage) + h.coverOffset;
            if (record < quint64(records))
                m.coverPath = QString::number(record);
        }
    }

    // «Julio Ferrán - Niebla (Spanish Edition)» → «Niebla».
    static QString cleanTitle(QString title, const BookMetadata &m)
    {
        static const QRegularExpression edition(
            QStringLiteral("\\s*\\((Spanish|English|Catalan) Edition\\)$"), QRegularExpression::CaseInsensitiveOption);
        title.remove(edition);
        for (const Contributor &c : m.contributors) {
            const QString prefix = c.name + QStringLiteral(" - ");
            if (title.size() > prefix.size() && title.startsWith(prefix, Qt::CaseInsensitive))
                title.remove(0, prefix.size());
            // También «Ferrán, Julio - Niebla».
            const qsizetype dash = title.indexOf(QLatin1String(" - "));
            if (dash > 0 && parseAuthor(title.left(dash)).key == parseAuthor(c.name).key)
                title.remove(0, dash + 3);
        }
        return title;
    }

    QString format_;
    QStringList extensions_;
};

} // namespace

std::unique_ptr<FormatReader> makeMobiReader()
{
    return std::make_unique<MobiReader>("mobi", QStringList { QStringLiteral("mobi"), QStringLiteral("prc") });
}

std::unique_ptr<FormatReader> makeAzw3Reader()
{
    return std::make_unique<MobiReader>("azw3", QStringList { QStringLiteral("azw3"), QStringLiteral("azw") });
}

} // namespace libros::formats
