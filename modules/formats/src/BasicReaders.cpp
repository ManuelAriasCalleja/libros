// Formatos con soporte básico (E-2): se reconocen y se catalogan con el nombre del fichero.
// Los metadatos internos de PDF, mobi, azw3 y fb2 llegarán en la fase 5; cuando un lector
// aprenda a leerlos, basta con subir su versión para que se vuelvan a leer.

#include "Readers.hpp"
#include "ZipArchive.hpp"

#include <functional>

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
    int version() const override { return 1; }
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

// Un cómic en zip: la portada es la primera página.
class ComicReader : public SignatureReader {
public:
    using SignatureReader::SignatureReader;

    QByteArray cover(QIODevice &device, const QString &) const override
    {
        constexpr quint64 maxPage = 32 * 1024 * 1024;
        static const QStringList images { QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("png"),
            QStringLiteral("gif"), QStringLiteral("webp") };
        try {
            const ZipArchive zip(device);
            const ZipEntry *first = nullptr;
            for (const ZipEntry &entry : zip.entries()) {
                if (images.contains(extensionOf(entry.name)) && !entry.name.startsWith(QLatin1String("__MACOSX"))
                    && (!first || entry.name.compare(first->name, Qt::CaseInsensitive) < 0))
                    first = &entry;
            }
            return first ? zip.read(*first, maxPage) : QByteArray();
        } catch (const ZipError &) {
            return {};
        }
    }
};

bool isMobi(const QByteArray &head) { return head.mid(60, 8) == "BOOKMOBI" || head.mid(60, 8) == "TEXtREAd"; }

// Un XML cuya primera etiqueta es FictionBook; puede llevar marca de orden de octetos y ser
// UTF-16.
bool isFb2(const QByteArray &head)
{
    if (head.startsWith("\xFF\xFE") || head.startsWith("\xFE\xFF"))
        return QByteArray(head).replace('\0', QByteArray()).contains("FictionBook");
    return head.contains("<FictionBook") || head.contains("<fb:FictionBook");
}

bool isZip(const QByteArray &head) { return head.startsWith("PK\x03\x04"); }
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

std::unique_ptr<FormatReader> makePdfReader()
{
    // La norma permite basura delante de la cabecera, dentro de los primeros 1024 octetos.
    return std::make_unique<SignatureReader>("pdf", QStringList { QStringLiteral("pdf") },
        [](const QByteArray &head) { return head.contains("%PDF-"); });
}

std::unique_ptr<FormatReader> makeMobiReader()
{
    return std::make_unique<SignatureReader>(
        "mobi", QStringList { QStringLiteral("mobi"), QStringLiteral("prc") }, isMobi);
}

std::unique_ptr<FormatReader> makeAzw3Reader()
{
    return std::make_unique<SignatureReader>(
        "azw3", QStringList { QStringLiteral("azw3"), QStringLiteral("azw") }, isMobi);
}

std::unique_ptr<FormatReader> makeFb2Reader()
{
    return std::make_unique<SignatureReader>("fb2", QStringList { QStringLiteral("fb2") }, isFb2);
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
