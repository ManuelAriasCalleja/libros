// Formatos con soporte básico (E-2): se reconocen y se catalogan con el nombre del fichero. Cuando
// un lector aprende a leer algo más, se sube su versión para que se vuelvan a leer.

#include "PdfInfo.hpp"
#include "Readers.hpp"
#include "SafeXml.hpp"
#include "ZipArchive.hpp"

#include "libros/Values.hpp"

#include <QXmlStreamReader>

#include <functional>

#include <algorithm>

namespace libros::formats {

namespace {

class SignatureReader : public FormatReader {
public:
    using Matcher = std::function<bool(const QByteArray &)>;

    // `lenient` acepta un fichero con la extensión de este formato; `strict` lo reconoce
    // aunque lleve otra. Sin `strict`, son lo mismo.
    SignatureReader(const char *format, QStringList extensions, Matcher lenient, Matcher strict = {},
        bool ambiguous = false)
        : format_(QLatin1String(format))
        , extensions_(std::move(extensions))
        , lenient_(std::move(lenient))
        , strict_(strict ? std::move(strict) : lenient_)
        , ambiguous_(ambiguous)
    {
    }

    QString format() const override { return format_; }
    QStringList extensions() const override { return extensions_; }
    // 2: se deduce mejor del nombre (letras estropeadas, orden del título y el autor).
    int version() const override { return 2; }
    bool extractsMetadata() const override { return false; }
    bool matchesSignature(const QByteArray &head) const override { return lenient_(head); }
    bool recognizes(const QByteArray &head) const override { return strict_(head); }
    bool ambiguous() const override { return ambiguous_; }
    ReadResult read(QIODevice &) const override { return {}; }

private:
    QString format_;
    QStringList extensions_;
    Matcher lenient_;
    Matcher strict_;
    bool ambiguous_;
};

bool isZip(const QByteArray &head) { return head.startsWith("PK\x03\x04"); }

// Un cómic en zip: la portada es la primera página.
class ComicReader : public SignatureReader {
public:
    using SignatureReader::SignatureReader;

    bool extractsMetadata() const override { return true; }
    // 3: que no se lean los datos que trae no es que esté estropeado.
    int version() const override { return 3; }

    // Los metadatos, si los hay, están en ComicInfo.xml.
    ReadResult read(QIODevice &device) const override
    {
        ReadResult result;
        try {
            const ZipArchive zip(device);
            const ZipEntry *entry = zip.find(QStringLiteral("ComicInfo.xml"));
            if (!entry)
                return result;
            if (entry->encrypted) {
                result.issue = IssueType::Protected;
                return result;
            }
            if (entry->method != 0 && entry->method != 8)
                return result; // comprimido de una forma que aquí no se entiende, pero que los lectores de cómics sí
            BookMetadata &m = result.metadata;
            SafeXml xml(decodeXml(zip.read(*entry, 4 * 1024 * 1024)));
            QString number;
            while (!xml.atEnd()) {
                xml.readNext();
                if (!xml.isStartElement() || xml.localName() == QLatin1String("ComicInfo"))
                    continue;
                const QString name = xml.localName();
                if (name == QLatin1String("Pages")) {
                    xml.skipCurrentElement();
                    continue;
                }
                const QString value = xml.elementText().simplified();
                if (name == QLatin1String("Title"))
                    m.title = value;
                else if (name == QLatin1String("Series"))
                    m.series = value;
                else if (name == QLatin1String("Number"))
                    number = value;
                else if (name == QLatin1String("Publisher"))
                    m.publisher = value;
                else if (name == QLatin1String("Year"))
                    m.date = normalizeDate(value);
                else if (name == QLatin1String("LanguageISO"))
                    m.language = normalizeLanguage(value);
                else if (name == QLatin1String("Summary"))
                    m.description = value;
                else if (name == QLatin1String("Writer") || name == QLatin1String("Penciller")) {
                    const QStringList people = value.split(QLatin1Char(','), Qt::SkipEmptyParts);
                    for (const QString &person : people)
                        m.contributors.append({ person.trimmed(), {},
                            name == QLatin1String("Writer") ? Role::Author : Role::Illustrator });
                }
            }
            bool ok = false;
            const double index = number.toDouble(&ok);
            if (ok)
                m.seriesIndex = index;
            // Los números sueltos de una colección no suelen llevar título propio.
            if (m.title.isEmpty() && !m.series.isEmpty())
                m.title = number.isEmpty() ? m.series : m.series + QLatin1Char(' ') + number;
        } catch (const ZipError &e) {
            // Un cbr que es un rar de verdad no se puede mirar por dentro, y no pasa nada.
            device.seek(0);
            if (isZip(device.read(4))) {
                result.readable = false;
                result.issue = IssueType::Corrupt;
                result.issueDetails = QString::fromUtf8(e.what());
            }
        }
        return result;
    }

    QByteArray cover(QIODevice &device, const QString &) const override
    {
        constexpr quint64 maxPage = 32 * 1024 * 1024;
        static const QStringList images { QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"),
            QStringLiteral("gif"), QStringLiteral("webp") };
        try {
            const ZipArchive zip(device);
            QList<const ZipEntry *> pages;
            for (const ZipEntry &entry : zip.entries()) {
                // «._p1.jpg» no es una imagen: es lo que macOS guarda al lado.
                if (images.contains(extensionOf(entry.name)) && !entry.name.startsWith(QLatin1String("__MACOSX"))
                    && !entry.name.section(QLatin1Char('/'), -1).startsWith(QLatin1Char('.')))
                    pages.append(&entry);
            }
            std::sort(pages.begin(), pages.end(), [](const ZipEntry *a, const ZipEntry *b) {
                return a->name.compare(b->name, Qt::CaseInsensitive) < 0;
            });
            // Si la primera está rota, la siguiente.
            for (qsizetype i = 0; i < std::min<qsizetype>(pages.size(), 4); ++i) {
                try {
                    const QByteArray data = zip.read(*pages[i], maxPage);
                    if (data.size() > 100)
                        return data;
                } catch (const ZipError &) {
                }
            }
            return {};
        } catch (const ZipError &) {
            return {};
        }
    }
};

bool isRar(const QByteArray &head) { return head.startsWith("Rar!\x1A\x07"); }
bool isOle(const QByteArray &head) { return head.startsWith("\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"); }
bool isRtf(const QByteArray &head) { return head.startsWith("{\\rtf"); }
bool isHtml(const QByteArray &head)
{
    const QByteArray lower = head.toLower();
    return lower.contains("<html") || lower.contains("<!doctype html");
}
bool never(const QByteArray &) { return false; }

// Todo ceros es lo que queda al recuperar un disco estropeado: no es texto de ninguna clase.
bool isText(const QByteArray &head)
{
    if (head.startsWith("\xFF\xFE") || head.startsWith("\xFE\xFF"))
        return true;
    return !head.contains('\0');
}

// Word 2 y 6, anteriores al formato OLE.
bool isOldWord(const QByteArray &head)
{
    return head.startsWith("\xDB\xA5") || head.startsWith("\xFE\x37") || head.startsWith("1\xBE");
}

} // namespace

// Lo que dice un PDF de sí mismo no es de fiar («Microsoft Word - x.doc», de «Administrador»): se
// da como indicio, y solo vale si concuerda con el nombre del fichero.
class PdfReader : public SignatureReader {
public:
    using SignatureReader::SignatureReader;

    ReadResult read(QIODevice &device) const override
    {
        ReadResult result;
        const PdfInfo info = readPdfInfo(device);
        result.metadata.weak = true;
        result.metadata.title = info.title;
        if (!info.author.isEmpty())
            result.metadata.contributors.append({ info.author, {}, Role::Author });
        return result;
    }
};

std::unique_ptr<FormatReader> makePdfReader()
{
    // La norma permite basura delante de la cabecera, dentro de los primeros 1024 octetos.
    return std::make_unique<PdfReader>("pdf", QStringList { QStringLiteral("pdf") },
        [](const QByteArray &head) { return head.contains("%PDF-"); });
}

std::unique_ptr<FormatReader> makeCbzReader()
{
    return std::make_unique<ComicReader>("cbz", QStringList { QStringLiteral("cbz") }, isZip, never);
}

void registerDocuments(ReaderRegistry &registry)
{
    const auto add = [&](const char *format, QStringList extensions, SignatureReader::Matcher lenient,
                         SignatureReader::Matcher strict = {}, bool ambiguous = false) {
        registry.add(std::make_unique<SignatureReader>(
            format, std::move(extensions), std::move(lenient), std::move(strict), ambiguous));
    };
    const auto starts = [](const char *signature) {
        return [signature](const QByteArray &head) { return head.startsWith(signature); };
    };

    // Un cbr puede ser un zip con la extensión cambiada: los programas de cómics lo abren igual.
    registry.add(std::make_unique<ComicReader>(
        "cbr", QStringList { QStringLiteral("cbr") }, [](const QByteArray &h) { return isRar(h) || isZip(h); }, never));
    add("cb7", { QStringLiteral("cb7") }, starts("7z\xBC\xAF\x27\x1C"), never);
    add("rtf", { QStringLiteral("rtf") }, isRtf);
    // A lo que se llama .doc es a veces un rtf o un html: Word los abre igual.
    add(
        "doc", { QStringLiteral("doc"), QStringLiteral("dot") },
        [](const QByteArray &h) { return isOle(h) || isRtf(h) || isZip(h) || isOldWord(h) || isText(h); }, isOle);
    add("docx", { QStringLiteral("docx") }, [](const QByteArray &h) { return isZip(h) || isOle(h); }, never);
    add("odt", { QStringLiteral("odt"), QStringLiteral("sxw") }, isZip, [](const QByteArray &h) {
        return isZip(h) && h.contains("mimetypeapplication/vnd.oasis.opendocument.text");
    });
    add("lit", { QStringLiteral("lit") }, starts("ITOLITLS"));
    add("chm", { QStringLiteral("chm") }, starts("ITSF"));
    add("djvu", { QStringLiteral("djvu"), QStringLiteral("djv") }, starts("AT&TFORM"));
    add("ps", { QStringLiteral("ps") }, [](const QByteArray &h) { return h.contains("%!PS"); });
    add("lrf", { QStringLiteral("lrf") }, [](const QByteArray &h) { return h.startsWith(QByteArray("L\0R\0F\0", 6)); });
    add("pdb", { QStringLiteral("pdb") }, [](const QByteArray &h) { return h.size() >= 78; }, never);
    add("mht", { QStringLiteral("mht"), QStringLiteral("mhtml") }, isText, never);
    add("html", { QStringLiteral("htm"), QStringLiteral("html"), QStringLiteral("xhtml") }, isText, isHtml, true);
    add("txt", { QStringLiteral("txt") }, isText, never, true);
}

bool isDocumentName(const QString &name)
{
    static const QStringList extensions { QStringLiteral("epub"), QStringLiteral("pdf"), QStringLiteral("mobi"),
        QStringLiteral("prc"), QStringLiteral("azw"), QStringLiteral("azw3"), QStringLiteral("fb2"),
        QStringLiteral("cbz"), QStringLiteral("cbr"), QStringLiteral("doc"), QStringLiteral("docx"),
        QStringLiteral("odt"), QStringLiteral("rtf"), QStringLiteral("txt"), QStringLiteral("htm"),
        QStringLiteral("html"), QStringLiteral("mht"), QStringLiteral("lit"), QStringLiteral("chm"),
        QStringLiteral("djvu"), QStringLiteral("ps"), QStringLiteral("pdb"), QStringLiteral("lrf"),
        QStringLiteral("zip"), QStringLiteral("rar"), QStringLiteral("ace"), QStringLiteral("7z"),
        QStringLiteral("exe") };
    return extensions.contains(extensionOf(name));
}

} // namespace libros::formats
