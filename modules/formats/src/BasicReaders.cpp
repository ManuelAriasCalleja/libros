// Formatos con soporte básico (E-2): se reconocen y se catalogan con el nombre del fichero.
// Los metadatos internos de PDF, mobi, azw3 y fb2 llegarán en la fase 5; cuando un lector
// aprenda a leerlos, basta con subir su versión para que se vuelvan a leer.

#include "Readers.hpp"

#include <functional>

namespace libros::formats {

namespace {

class SignatureReader : public FormatReader {
public:
    using Matcher = std::function<bool(const QByteArray &)>;

    SignatureReader(QString format, QStringList extensions, Matcher matcher)
        : format_(std::move(format))
        , extensions_(std::move(extensions))
        , matcher_(std::move(matcher))
    {
    }

    QString format() const override { return format_; }
    QStringList extensions() const override { return extensions_; }
    int version() const override { return 1; }
    bool extractsMetadata() const override { return false; }
    bool matchesSignature(const QByteArray &head) const override { return matcher_(head); }
    ReadResult read(QIODevice &) const override { return {}; }

private:
    QString format_;
    QStringList extensions_;
    Matcher matcher_;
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

} // namespace

std::unique_ptr<FormatReader> makePdfReader()
{
    // La norma permite basura delante de la cabecera, dentro de los primeros 1024 octetos.
    return std::make_unique<SignatureReader>(QStringLiteral("pdf"), QStringList { QStringLiteral("pdf") },
        [](const QByteArray &head) { return head.contains("%PDF-"); });
}

std::unique_ptr<FormatReader> makeMobiReader()
{
    return std::make_unique<SignatureReader>(
        QStringLiteral("mobi"), QStringList { QStringLiteral("mobi"), QStringLiteral("prc") }, isMobi);
}

std::unique_ptr<FormatReader> makeAzw3Reader()
{
    return std::make_unique<SignatureReader>(
        QStringLiteral("azw3"), QStringList { QStringLiteral("azw3"), QStringLiteral("azw") }, isMobi);
}

std::unique_ptr<FormatReader> makeFb2Reader()
{
    return std::make_unique<SignatureReader>(
        QStringLiteral("fb2"), QStringList { QStringLiteral("fb2") }, isFb2);
}

std::unique_ptr<FormatReader> makeCbzReader()
{
    return std::make_unique<SignatureReader>(QStringLiteral("cbz"), QStringList { QStringLiteral("cbz") },
        [](const QByteArray &head) { return head.startsWith("PK\x03\x04"); });
}

} // namespace libros::formats
