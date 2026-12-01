#include "RarIndex.hpp"

#include "OemText.hpp"

#include <QtEndian>

namespace libros::formats {

namespace {

constexpr qint64 maxHeader = 1024 * 1024;
constexpr int maxBlocks = 200'000;

// El nombre Unicode de RAR 2 a 4: va detrás del corriente, abreviado contando con él.
QString unicodeName(const QByteArray &plain, const QByteArray &packed)
{
    QString out;
    qsizetype at = 0;
    const auto next = [&]() -> int { return at < packed.size() ? static_cast<uchar>(packed[at++]) : -1; };
    const int high = next();
    if (high < 0)
        return {};
    int flags = 0;
    int bits = 0;
    while (at < packed.size() && out.size() < 4096) {
        if (bits == 0) {
            flags = next();
            bits = 8;
        }
        const int kind = (flags >> 6) & 3;
        flags = (flags << 2) & 0xFF;
        bits -= 2;
        if (kind == 0 || kind == 1) {
            const int low = next();
            if (low < 0)
                break;
            out += QChar(ushort(kind == 0 ? low : low | (high << 8)));
        } else if (kind == 2) {
            const int low = next();
            const int up = next();
            if (up < 0)
                break;
            out += QChar(ushort(low | (up << 8)));
        } else {
            int length = next();
            if (length < 0)
                break;
            const int correction = length & 0x80 ? next() : 0;
            for (length = (length & 0x7F) + 2; length > 0 && out.size() < plain.size(); --length) {
                const int c = static_cast<uchar>(plain[out.size()]);
                out += QChar(ushort(correction ? ((c + correction) & 0xFF) | (high << 8) : c));
            }
        }
    }
    return out;
}

// RAR 2 a 4: cada bloque empieza por CRC (2), tipo (1), marcas (2) y tamaño (2).
RarIndex readVersion4(QIODevice &device, int maximum)
{
    RarIndex index;
    qint64 position = 7;
    for (int i = 0; i < maxBlocks && position + 7 <= device.size(); ++i) {
        if (!device.seek(position))
            return index;
        const QByteArray base = device.read(7);
        if (base.size() != 7)
            return index;
        const auto type = static_cast<uchar>(base[2]);
        const quint16 flags = qFromLittleEndian<quint16>(base.constData() + 3);
        const quint16 size = qFromLittleEndian<quint16>(base.constData() + 5);
        if (size < 7 || type < 0x72 || type > 0x7B)
            return index;
        if (type == 0x73 && (flags & 0x0080)) {
            index.encrypted = true;
            return index;
        }
        if (type == 0x7B) { // fin del archivo
            index.complete = true;
            return index;
        }
        const QByteArray header = base + device.read(size - 7);
        if (header.size() != size)
            return index;
        quint64 data = 0;
        if (type == 0x74 || type == 0x7A) { // fichero, o servicio (comentarios, permisos)
            if (size < 32)
                return index;
            data = qFromLittleEndian<quint32>(header.constData() + 7);
            const quint16 nameSize = qFromLittleEndian<quint16>(header.constData() + 26);
            qsizetype namePosition = 32;
            if (flags & 0x0100) { // ficheros de más de 4 GB
                if (size < 40)
                    return index;
                data |= quint64(qFromLittleEndian<quint32>(header.constData() + 32)) << 32;
                namePosition = 40;
            }
            const bool directory = (flags & 0x00E0) == 0x00E0;
            if (type == 0x74 && (flags & 0x0004))
                index.passwords = true;
            if (type == 0x74 && !directory && namePosition + nameSize <= size && index.names.size() < maximum) {
                QByteArray name = header.mid(namePosition, nameSize);
                // Con la marca 0x200 van dos nombres: el corriente y, tras un cero, el Unicode.
                QString decoded;
                if (const qsizetype zero = name.indexOf('\0'); zero >= 0) {
                    const QByteArray packed = name.mid(zero + 1);
                    name.truncate(zero);
                    if (flags & 0x0200)
                        decoded = unicodeName(name, packed);
                }
                if (decoded.isEmpty())
                    decoded = decodeOem(name);
                index.names << decoded.replace(QLatin1Char('\\'), QLatin1Char('/'));
            }
        } else if (flags & 0x8000) {
            if (size < 11)
                return index;
            data = qFromLittleEndian<quint32>(header.constData() + 7);
        }
        if (data > static_cast<quint64>(device.size()))
            return index;
        position += size + static_cast<qint64>(data);
    }
    // Los rar antiguos no llevan bloque final.
    index.complete = position == device.size();
    return index;
}

// Entero de longitud variable de RAR 5: siete bits por octeto.
bool readVint(const QByteArray &data, qsizetype &position, quint64 &value)
{
    value = 0;
    for (int shift = 0; shift < 63 && position < data.size(); shift += 7) {
        const auto byte = static_cast<uchar>(data[position++]);
        value |= quint64(byte & 0x7F) << shift;
        if (!(byte & 0x80))
            return true;
    }
    return false;
}

RarIndex readVersion5(QIODevice &device, int maximum)
{
    RarIndex index;
    qint64 position = 8;
    for (int i = 0; i < maxBlocks && position + 7 <= device.size(); ++i) {
        if (!device.seek(position))
            return index;
        const QByteArray start = device.read(4 + 10);
        qsizetype p = 4; // el CRC
        quint64 headerSize = 0;
        if (!readVint(start, p, headerSize) || headerSize == 0 || headerSize > quint64(maxHeader))
            return index;
        if (!device.seek(position + p))
            return index;
        const QByteArray header = device.read(static_cast<qint64>(headerSize));
        if (quint64(header.size()) != headerSize)
            return index;
        const qint64 afterHeader = position + p + header.size();

        qsizetype h = 0;
        quint64 type = 0, flags = 0, extra = 0, data = 0;
        if (!readVint(header, h, type) || !readVint(header, h, flags))
            return index;
        if ((flags & 1) && !readVint(header, h, extra))
            return index;
        if ((flags & 2) && !readVint(header, h, data))
            return index;
        if (type == 4) {
            index.encrypted = true;
            return index;
        }
        if (type == 5) {
            index.complete = true;
            return index;
        }
        if (type == 2 && index.names.size() < maximum) {
            quint64 fileFlags = 0, unpacked = 0, attributes = 0, compression = 0, host = 0, nameSize = 0;
            bool ok = readVint(header, h, fileFlags) && readVint(header, h, unpacked)
                && readVint(header, h, attributes);
            if (fileFlags & 2)
                h += 4; // fecha
            if (fileFlags & 4)
                h += 4; // CRC
            ok = ok && readVint(header, h, compression) && readVint(header, h, host)
                && readVint(header, h, nameSize);
            if (!ok || nameSize > quint64(header.size()) || h + qsizetype(nameSize) > header.size())
                return index;
            if (!(fileFlags & 1)) // no es una carpeta
                index.names << decodeOem(header.mid(h, qsizetype(nameSize)));
            // Los datos extra van al final de la cabecera: el 1 es el cifrado.
            if (extra > 0 && extra <= quint64(header.size())) {
                qsizetype e = header.size() - qsizetype(extra);
                quint64 recordSize = 0, recordType = 0;
                for (int guard = 0; guard < 64 && e < header.size() && readVint(header, e, recordSize); ++guard) {
                    const qsizetype record = e;
                    if (!readVint(header, e, recordType) || recordSize > quint64(header.size()))
                        break;
                    index.passwords = index.passwords || recordType == 1;
                    e = record + qsizetype(recordSize);
                }
            }
        }
        if (data > static_cast<quint64>(device.size()))
            return index;
        position = afterHeader + static_cast<qint64>(data);
    }
    return index;
}

} // namespace

RarIndex readRarIndex(QIODevice &device, int maximum)
{
    if (!device.seek(0))
        return {};
    const QByteArray head = device.read(8);
    if (head == QByteArray("Rar!\x1A\x07\x01\x00", 8))
        return readVersion5(device, maximum);
    if (head.startsWith(QByteArray("Rar!\x1A\x07\x00", 7)))
        return readVersion4(device, maximum);
    return {};
}

} // namespace libros::formats
