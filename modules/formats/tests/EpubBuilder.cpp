#include "EpubBuilder.hpp"

#include <QtEndian>

#include <zlib.h>

namespace libros::test {

namespace {

void put16(QByteArray &out, quint32 v)
{
    const quint16 le = qToLittleEndian(quint16(v));
    out.append(reinterpret_cast<const char *>(&le), 2);
}

void put32(QByteArray &out, quint32 v)
{
    const quint32 le = qToLittleEndian(v);
    out.append(reinterpret_cast<const char *>(&le), 4);
}

QByteArray rawDeflate(const QByteArray &data)
{
    z_stream s {};
    deflateInit2(&s, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
    QByteArray out(int(deflateBound(&s, uLong(data.size()))), Qt::Uninitialized);
    s.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.constData()));
    s.avail_in = uInt(data.size());
    s.next_out = reinterpret_cast<Bytef *>(out.data());
    s.avail_out = uInt(out.size());
    deflate(&s, Z_FINISH);
    out.resize(qsizetype(s.total_out));
    deflateEnd(&s);
    return out;
}

} // namespace

ZipBuilder &ZipBuilder::add(const QString &name, const QByteArray &data, bool deflate)
{
    files_.append({ name, data });
    deflate_.append(deflate);
    return *this;
}

QByteArray ZipBuilder::build() const
{
    QByteArray out, dir;
    for (qsizetype i = 0; i < files_.size(); ++i) {
        const QByteArray name = files_[i].first.toUtf8();
        const QByteArray &data = files_[i].second;
        const QByteArray packed = deflate_[i] ? rawDeflate(data) : data;
        const auto crc = quint32(crc32(0, reinterpret_cast<const Bytef *>(data.constData()), uInt(data.size())));
        const quint32 offset = quint32(out.size());
        const quint32 method = deflate_[i] ? 8 : 0;

        put32(out, 0x04034b50);
        put16(out, 20);
        put16(out, 0x800);
        put16(out, method);
        put32(out, 0);
        put32(out, crc);
        put32(out, quint32(packed.size()));
        put32(out, quint32(data.size()));
        put16(out, quint32(name.size()));
        put16(out, 0);
        out += name + packed;

        put32(dir, 0x02014b50);
        put16(dir, 20);
        put16(dir, 20);
        put16(dir, 0x800);
        put16(dir, method);
        put32(dir, 0);
        put32(dir, crc);
        put32(dir, quint32(packed.size()));
        put32(dir, quint32(data.size()));
        put16(dir, quint32(name.size()));
        put16(dir, 0);
        put16(dir, 0);
        put16(dir, 0);
        put16(dir, 0);
        put32(dir, 0);
        put32(dir, offset);
        dir += name;
    }
    const quint32 dirOffset = quint32(out.size());
    out += dir;
    put32(out, 0x06054b50);
    put16(out, 0);
    put16(out, 0);
    put16(out, quint32(files_.size()));
    put16(out, quint32(files_.size()));
    put32(out, quint32(dir.size()));
    put32(out, dirOffset);
    put16(out, 0);
    return out;
}

QByteArray makeEpub(const EpubOptions &o)
{
    ZipBuilder zip;
    zip.add(QStringLiteral("mimetype"), "application/epub+zip", false);
    if (o.container) {
        zip.add(QStringLiteral("META-INF/container.xml"),
            "<?xml version=\"1.0\"?><container version=\"1.0\" "
            "xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\"><rootfiles><rootfile full-path=\""
                + o.opfPath.toUtf8()
                + "\" media-type=\"application/oebps-package+xml\"/></rootfiles></container>");
    }
    if (!o.encryption.isEmpty())
        zip.add(QStringLiteral("META-INF/encryption.xml"), o.encryption);
    zip.add(o.opfPath,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?><package xmlns=\"http://www.idpf.org/2007/opf\" version=\""
            + o.version.toUtf8()
            + "\"><metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
              "xmlns:opf=\"http://www.idpf.org/2007/opf\">"
            + o.metadata + "</metadata><manifest>" + o.manifest + "</manifest><guide>" + o.guide
            + "</guide></package>");
    zip.add(QStringLiteral("OEBPS/texto.xhtml"), "<html><body><p>Hola.</p></body></html>" + o.padding);
    zip.add(QStringLiteral("OEBPS/img/portada.jpg"), o.cover.isEmpty() ? QByteArray("\xFF\xD8\xFF\xE0 portada", 12) : o.cover);
    return zip.build();
}

QByteArray simpleEpub(const QString &title, const QString &author, const QByteArray &padding)
{
    EpubOptions o;
    o.metadata = "<dc:title>" + title.toHtmlEscaped().toUtf8() + "</dc:title><dc:creator>"
        + author.toHtmlEscaped().toUtf8() + "</dc:creator><dc:language>es</dc:language>";
    o.padding = padding;
    return makeEpub(o);
}

} // namespace libros::test
