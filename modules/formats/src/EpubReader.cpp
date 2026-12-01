#include "OpfParser.hpp"
#include "Readers.hpp"
#include "SafeXml.hpp"
#include "ZipArchive.hpp"

#include <QUrl>
#include <QXmlStreamReader>

#include <utility>

namespace libros::formats {

namespace {

constexpr quint64 maxXml = 4 * 1024 * 1024; // un OPF normal ocupa unos KB
constexpr quint64 maxCover = 32 * 1024 * 1024;

// «OEBPS/../portada.jpg» → «portada.jpg», y sin los %20 de las URL.
QString resolvePath(const QString &base, const QString &href)
{
    const QString decoded = QUrl::fromPercentEncoding(href.toUtf8());
    QStringList parts = base.split(QLatin1Char('/'));
    parts.removeLast();
    const QStringList pieces = decoded.split(QLatin1Char('/'));
    for (const QString &piece : pieces) {
        if (piece == QLatin1String("..")) {
            if (!parts.isEmpty())
                parts.removeLast();
        } else if (!piece.isEmpty() && piece != QLatin1String(".")) {
            parts << piece;
        }
    }
    return parts.join(QLatin1Char('/'));
}

// El cifrado de tipos de letra (ofuscación) no impide leer el libro; el de lo demás es DRM.
bool encryptsContent(const QByteArray &encryptionXml)
{
    SafeXml xml(decodeXml(encryptionXml));
    QString algorithm;
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement())
            continue;
        if (xml.localName() == QLatin1String("EncryptionMethod"))
            algorithm = xml.attribute("Algorithm");
        if (xml.localName() == QLatin1String("CipherReference")) {
            const bool font = algorithm == QLatin1String("http://www.idpf.org/2008/embedding")
                || algorithm == QLatin1String("http://ns.adobe.com/pdf/enc#RC");
            if (!font)
                return true;
        }
    }
    return false;
}

class EpubReader : public FormatReader {
public:
    QString format() const override { return QStringLiteral("epub"); }
    QStringList extensions() const override { return { QStringLiteral("epub") }; }
    int version() const override { return 2; }
    bool extractsMetadata() const override { return true; }

    bool matchesSignature(const QByteArray &head) const override
    {
        // Muchos epub no llevan «mimetype» al principio, aunque la norma lo pide: basta con
        // que sea un zip. Un cbz lo es también, pero su extensión lo distingue.
        return head.startsWith("PK\x03\x04");
    }

    bool recognizes(const QByteArray &head) const override
    {
        return matchesSignature(head) && head.contains("mimetypeapplication/epub+zip");
    }

    ReadResult read(QIODevice &device) const override
    {
        ReadResult result;
        const auto fail = [&](IssueType type, const QString &details) {
            result.readable = false;
            result.issue = type;
            result.issueDetails = details;
            return result;
        };

        try {
            const ZipArchive zip(device);
            QString opfPath;
            if (const ZipEntry *container = zip.find(QStringLiteral("META-INF/container.xml")))
                opfPath = opfPathFromContainer(zip.read(*container, maxXml));
            const ZipEntry *opf = opfPath.isEmpty() ? nullptr : zip.find(opfPath);
            if (!opf) {
                // Sin container.xml, o si apunta mal, vale cualquier OPF que haya dentro.
                for (const ZipEntry &entry : zip.entries()) {
                    if (entry.name.endsWith(QLatin1String(".opf"), Qt::CaseInsensitive)) {
                        opf = &entry;
                        break;
                    }
                }
            }
            if (!opf)
                return fail(IssueType::Corrupt, QStringLiteral("no contiene la descripción del libro"));

            const OpfDocument doc = parseOpf(zip.read(*opf, maxXml));
            result.metadata = doc.metadata;
            if (!result.metadata.coverPath.isEmpty()) {
                const QString cover = resolvePath(opf->name, result.metadata.coverPath);
                const ZipEntry *entry = zip.find(cover);
                // Hay programas que guardan el nombre tal cual, con los %20.
                if (!entry)
                    entry = zip.find(opf->name.section(QLatin1Char('/'), 0, -2, QString::SectionIncludeTrailingSep)
                        + result.metadata.coverPath);
                result.metadata.coverPath = entry ? entry->name : QString();
            }
            if (!doc.complete) {
                if (result.metadata.title.isEmpty())
                    return fail(IssueType::Corrupt, doc.error);
                result.issue = IssueType::Corrupt;
                result.issueDetails = doc.error;
            }

            const ZipEntry *encryption = zip.find(QStringLiteral("META-INF/encryption.xml"));
            if (encryption && encryptsContent(zip.read(*encryption, maxXml)))
                result.issue = IssueType::Protected;
        } catch (const ZipError &e) {
            return fail(IssueType::Corrupt, QString::fromUtf8(e.what()));
        }
        return result;
    }

    QByteArray cover(QIODevice &device, const QString &coverPath) const override
    {
        if (coverPath.isEmpty())
            return {};
        try {
            const ZipArchive zip(device);
            const ZipEntry *entry = zip.find(coverPath);
            return entry ? zip.read(*entry, maxCover) : QByteArray();
        } catch (const ZipError &) {
            return {};
        }
    }
};

} // namespace

std::unique_ptr<FormatReader> makeEpubReader() { return std::make_unique<EpubReader>(); }

} // namespace libros::formats
