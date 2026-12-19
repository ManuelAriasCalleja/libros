#include "ZipArchive.hpp"

#include "OemText.hpp"

#include <QtEndian>

#include <algorithm>
#include <zlib.h>

namespace libros::formats {

namespace {

constexpr quint64 maxDirectory = 64 * 1024 * 1024;
constexpr quint64 maxEntries = 200'000;

quint16 u16(const QByteArray &d, qsizetype p) { return qFromLittleEndian<quint16>(d.constData() + p); }
quint32 u32(const QByteArray &d, qsizetype p) { return qFromLittleEndian<quint32>(d.constData() + p); }
quint64 u64(const QByteArray &d, qsizetype p) { return qFromLittleEndian<quint64>(d.constData() + p); }

// El nombre Unicode que ponen algunos programas aparte (campo 0x7075), si es de este nombre.
QString unicodeName(const QByteArray &raw, const QByteArray &extra)
{
    for (qsizetype x = 0; x + 4 <= extra.size();) {
        const quint16 id = u16(extra, x);
        const quint16 size = u16(extra, x + 2);
        if (id == 0x7075 && size > 5 && x + 4 + size <= extra.size() && extra[x + 4] == 1
            && u32(extra, x + 5) == crc32(0, reinterpret_cast<const Bytef *>(raw.constData()), uInt(raw.size())))
            return QString::fromUtf8(extra.mid(x + 9, size - 5));
        x += 4 + size;
    }
    return {};
}

} // namespace

QByteArray ZipArchive::readAt(quint64 offset, quint64 size) const
{
    const auto total = static_cast<quint64>(device_.size());
    if (offset > total || size > total - offset)
        throw ZipError("el fichero está truncado");
    if (!device_.seek(static_cast<qint64>(offset)))
        throw ZipError("no se puede leer");
    QByteArray data = device_.read(static_cast<qint64>(size));
    if (static_cast<quint64>(data.size()) != size)
        throw ZipError("no se puede leer");
    return data;
}

ZipArchive::ZipArchive(QIODevice &device)
    : device_(device)
{
    const auto total = static_cast<quint64>(device.size());
    // El registro final está en los últimos 22 octetos más el comentario, que puede medir
    // hasta 64 KiB.
    const quint64 tail = std::min<quint64>(total, 22 + 65535);
    if (tail < 22)
        throw ZipError("no es un fichero zip");
    const QByteArray end = readAt(total - tail, tail);
    // Puede haber varios candidatos: el comentario también puede llevar esas cuatro letras. El bueno es
    // aquel cuyo comentario llega justo al final; y, si no hay, con el que cuadra lo demás.
    std::string problem = "falta el índice del fichero zip";
    int tries = 0;
    for (const bool exact : { true, false }) {
        for (qsizetype i = end.size() - 22; i >= 0 && tries < 20; --i) {
            if (u32(end, i) != 0x06054b50)
                continue;
            const qsizetype last = i + 22 + u16(end, i + 20);
            if (exact ? last != end.size() : last >= end.size())
                continue;
            ++tries;
            try {
                readDirectory(end, i, total - tail + static_cast<quint64>(i), total);
                return;
            } catch (const ZipError &e) {
                if (tries == 1)
                    problem = e.what();
                entries_.clear();
                byName_.clear();
                byLowerName_.clear();
            }
        }
    }
    throw ZipError(problem);
}

void ZipArchive::readDirectory(const QByteArray &end, qsizetype pos, quint64 endOffset, quint64 total)
{
    quint64 count = u16(end, pos + 10);
    quint64 dirSize = u32(end, pos + 12);
    quint64 dirOffset = u32(end, pos + 16);
    if ((count == 0xffff || dirSize == 0xffffffff || dirOffset == 0xffffffff) && endOffset >= 20) {
        const QByteArray locator = readAt(endOffset - 20, 20);
        if (u32(locator, 0) == 0x07064b50) {
            const QByteArray end64 = readAt(u64(locator, 8), 56);
            if (u32(end64, 0) != 0x06064b50)
                throw ZipError("índice zip64 estropeado");
            count = u64(end64, 32);
            dirSize = u64(end64, 40);
            dirOffset = u64(end64, 48);
        }
    }
    if (dirSize > maxDirectory || count > maxEntries)
        throw ZipError("índice zip desmesurado");

    // Si alguien ha puesto algo delante (un descompresor, la marca de un zip partido), las
    // posiciones del índice se quedan cortas en lo que mida.
    quint64 shift = 0;
    const auto startsDirectory = [&](quint64 offset) {
        return offset <= total && total - offset >= 4 && u32(readAt(offset, 4), 0) == 0x02014b50;
    };
    if (count > 0 && !startsDirectory(dirOffset) && dirSize <= endOffset && endOffset - dirSize > dirOffset
        && startsDirectory(endOffset - dirSize)) {
        shift = endOffset - dirSize - dirOffset;
        dirOffset += shift;
    }

    const QByteArray dir = readAt(dirOffset, dirSize);
    qsizetype p = 0;
    for (quint64 i = 0; i < count; ++i) {
        if (p + 46 > dir.size() || u32(dir, p) != 0x02014b50)
            throw ZipError("índice zip estropeado");
        ZipEntry e;
        const quint16 flags = u16(dir, p + 8);
        e.encrypted = flags & 1;
        e.method = u16(dir, p + 10);
        e.crc = u32(dir, p + 16);
        e.compressedSize = u32(dir, p + 20);
        e.size = u32(dir, p + 24);
        const quint16 nameLength = u16(dir, p + 28);
        const quint16 extraLength = u16(dir, p + 30);
        const quint16 commentLength = u16(dir, p + 32);
        e.headerOffset = u32(dir, p + 42);
        if (p + 46 + nameLength + extraLength + commentLength > dir.size())
            throw ZipError("índice zip estropeado");
        const QByteArray rawName = dir.mid(p + 46, nameLength);
        e.name = unicodeName(rawName, dir.mid(p + 46 + nameLength, extraLength));
        if (e.name.isEmpty())
            e.name = decodeOem(rawName);
        e.name.replace(QLatin1Char('\\'), QLatin1Char('/'));
        // Campo extra zip64: solo trae los valores que no caben en 32 bits, en este orden.
        qsizetype x = p + 46 + nameLength;
        const qsizetype extraEnd = x + extraLength;
        while (x + 4 <= extraEnd) {
            const quint16 id = u16(dir, x);
            const quint16 size = u16(dir, x + 2);
            qsizetype v = x + 4;
            const qsizetype fieldEnd = std::min<qsizetype>(v + size, extraEnd);
            if (id == 1) {
                const auto take = [&](quint64 &value) {
                    if (value == 0xffffffff && v + 8 <= fieldEnd) {
                        value = u64(dir, v);
                        v += 8;
                    }
                };
                take(e.size);
                take(e.compressedSize);
                take(e.headerOffset);
            }
            x += 4 + size;
        }
        e.headerOffset += shift;
        p += 46 + nameLength + extraLength + commentLength;
        byName_.insert(e.name, entries_.size());
        byLowerName_.insert(e.name.normalized(QString::NormalizationForm_C).toLower(), entries_.size());
        entries_.push_back(std::move(e));
    }
}

const ZipEntry *ZipArchive::find(const QString &name) const
{
    if (const auto it = byName_.constFind(name); it != byName_.constEnd())
        return &entries_[*it];
    if (const auto it = byLowerName_.constFind(name.normalized(QString::NormalizationForm_C).toLower()); it != byLowerName_.constEnd())
        return &entries_[*it];
    return nullptr;
}

QByteArray ZipArchive::read(const ZipEntry &entry, quint64 maximum) const
{
    if (entry.encrypted)
        throw ZipError("el contenido está cifrado");
    if (entry.size > maximum || entry.compressedSize > maximum)
        throw ZipError("el contenido es desmesurado");
    const QByteArray header = readAt(entry.headerOffset, 30);
    if (u32(header, 0) != 0x04034b50)
        throw ZipError("el fichero zip está estropeado");
    const quint64 data = entry.headerOffset + 30 + u16(header, 26) + u16(header, 28);
    const QByteArray raw = readAt(data, entry.compressedSize);

    QByteArray out;
    if (entry.method == 0) {
        out = raw;
    } else if (entry.method == 8) {
        // Un octeto de más, para notar si sale más de lo anunciado.
        out.resize(static_cast<qsizetype>(entry.size) + 1);
        z_stream stream {};
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
            throw ZipError("falta memoria");
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(raw.constData()));
        stream.avail_in = static_cast<uInt>(raw.size());
        stream.next_out = reinterpret_cast<Bytef *>(out.data());
        stream.avail_out = static_cast<uInt>(out.size());
        const int status = inflate(&stream, Z_FINISH);
        const auto produced = static_cast<qsizetype>(stream.total_out);
        inflateEnd(&stream);
        if (status != Z_STREAM_END)
            throw ZipError("el contenido comprimido está estropeado");
        out.resize(produced);
    } else {
        throw ZipError("método de compresión desconocido");
    }
    if (static_cast<quint64>(out.size()) != entry.size)
        throw ZipError("el contenido no mide lo que debería");
    const auto crc = static_cast<quint32>(
        crc32(0, reinterpret_cast<const Bytef *>(out.constData()), static_cast<uInt>(out.size())));
    if (crc != entry.crc)
        throw ZipError("el contenido está estropeado (suma de control)");
    return out;
}

} // namespace libros::formats
