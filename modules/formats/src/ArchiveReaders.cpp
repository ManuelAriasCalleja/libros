#include "RarIndex.hpp"
#include "Readers.hpp"
#include "ZipArchive.hpp"

#include <QSet>

namespace libros::formats {

namespace {

// Un comprimido con miles de ficheros no es un libro: con estos nombres basta para buscar.
constexpr int maxNames = 500;

// Los nombres que merece la pena guardar: los de los documentos, sin extensión ni ruta, y los
// de las carpetas. Sin repetir.
QStringList documentNames(const QStringList &paths)
{
    QStringList out;
    QSet<QString> seen;
    const auto add = [&](const QString &name) {
        if (!name.isEmpty() && !seen.contains(name) && out.size() < maxNames) {
            seen.insert(name);
            out << name;
        }
    };
    for (const QString &path : paths) {
        if (!isDocumentName(path))
            continue;
        const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (qsizetype i = 0; i + 1 < parts.size(); ++i)
            add(parts[i]);
        if (!parts.isEmpty())
            add(parts.last().section(QLatin1Char('.'), 0, -2));
    }
    return out;
}

ReadResult corrupt(const QString &details)
{
    ReadResult result;
    result.readable = false;
    result.issue = IssueType::Corrupt;
    result.issueDetails = details;
    return result;
}

class ArchiveReader : public FormatReader {
public:
    int version() const override { return 3; }
    bool extractsMetadata() const override { return false; }
    bool ambiguous() const override { return true; }
    QStringList extensions() const override { return { format() }; }
};

class ZipReader : public ArchiveReader {
public:
    QString format() const override { return QStringLiteral("zip"); }
    // «PK\5\6» es un zip sin nada dentro; «PK00», uno que se preparó para partirlo en discos
    // y al final cupo en uno solo.
    bool matchesSignature(const QByteArray &head) const override
    {
        return head.startsWith("PK\x03\x04") || head.startsWith("PK\x05\x06") || head.startsWith("PK00PK\x03\x04");
    }

    ReadResult read(QIODevice &device) const override
    {
        try {
            const ZipArchive zip(device);
            QStringList names;
            bool encrypted = false;
            for (const ZipEntry &entry : zip.entries()) {
                encrypted = encrypted || entry.encrypted;
                names << entry.name;
            }
            ReadResult result;
            result.metadata.contents = documentNames(names);
            if (zip.entries().empty())
                result.issue = IssueType::Empty;
            else if (encrypted)
                result.issue = IssueType::Protected;
            return result;
        } catch (const ZipError &e) {
            return corrupt(QString::fromUtf8(e.what()));
        }
    }
};

class RarReader : public ArchiveReader {
public:
    QString format() const override { return QStringLiteral("rar"); }
    bool matchesSignature(const QByteArray &head) const override { return head.startsWith("Rar!\x1A\x07"); }

    ReadResult read(QIODevice &device) const override
    {
        const RarIndex index = readRarIndex(device, maxNames);
        if (index.names.isEmpty() && !index.complete && !index.encrypted)
            return corrupt(QStringLiteral("no se puede leer el índice"));
        ReadResult result;
        result.metadata.contents = documentNames(index.names);
        if (index.encrypted || index.passwords)
            result.issue = IssueType::Protected;
        return result;
    }
};

// Se catalogan por su nombre, sin mirar dentro.
class OpaqueArchiveReader : public ArchiveReader {
public:
    OpaqueArchiveReader(const char *format, qsizetype offset, QByteArray signature)
        : format_(QLatin1String(format))
        , offset_(offset)
        , signature_(std::move(signature))
    {
    }

    QString format() const override { return format_; }
    bool matchesSignature(const QByteArray &head) const override
    {
        return head.mid(offset_, signature_.size()) == signature_;
    }
    ReadResult read(QIODevice &) const override { return {}; }

private:
    QString format_;
    qsizetype offset_;
    QByteArray signature_;
};

} // namespace

void registerArchives(ReaderRegistry &registry)
{
    registry.add(std::make_unique<ZipReader>());
    registry.add(std::make_unique<RarReader>());
    registry.add(std::make_unique<OpaqueArchiveReader>("7z", 0, QByteArray("7z\xBC\xAF\x27\x1C", 6)));
    registry.add(std::make_unique<OpaqueArchiveReader>("ace", 7, QByteArray("**ACE**")));
}

} // namespace libros::formats
