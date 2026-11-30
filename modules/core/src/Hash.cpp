#include "libros/Hash.hpp"

#include <QtEndian>

#include <algorithm>
#include <cstring>

namespace libros {

namespace {

constexpr quint64 p1 = 11400714785074694791ULL;
constexpr quint64 p2 = 14029467366897019727ULL;
constexpr quint64 p3 = 1609587929392839161ULL;
constexpr quint64 p4 = 9650029242287828579ULL;
constexpr quint64 p5 = 2870177450012600261ULL;

constexpr quint64 rotl(quint64 x, int r) { return (x << r) | (x >> (64 - r)); }

quint64 round64(quint64 acc, quint64 input)
{
    acc += input * p2;
    acc = rotl(acc, 31);
    return acc * p1;
}

quint64 mergeRound(quint64 acc, quint64 value)
{
    acc ^= round64(0, value);
    return acc * p1 + p4;
}

// Versión por partes: se le van dando trozos de cualquier tamaño.
class Xxh64State {
public:
    explicit Xxh64State(quint64 seed)
        : v1_(seed + p1 + p2)
        , v2_(seed + p2)
        , v3_(seed)
        , v4_(seed - p1)
        , seed_(seed)
    {
    }

    void update(const void *data, size_t size)
    {
        auto *p = static_cast<const uchar *>(data);
        total_ += size;
        const size_t held = buffered_ & 31; // nunca llega a 32; así lo sabe también el compilador
        if (held + size < 32) {
            if (size)
                std::memcpy(buffer_ + held, p, size);
            buffered_ = held + size;
            return;
        }
        if (held) {
            const size_t fill = 32 - held;
            std::memcpy(buffer_ + held, p, fill);
            consume(buffer_);
            p += fill;
            size -= fill;
        }
        for (; size >= 32; p += 32, size -= 32)
            consume(p);
        if (size)
            std::memcpy(buffer_, p, size);
        buffered_ = size;
    }

    quint64 digest() const
    {
        quint64 h;
        if (total_ >= 32) {
            h = rotl(v1_, 1) + rotl(v2_, 7) + rotl(v3_, 12) + rotl(v4_, 18);
            h = mergeRound(h, v1_);
            h = mergeRound(h, v2_);
            h = mergeRound(h, v3_);
            h = mergeRound(h, v4_);
        } else {
            h = seed_ + p5;
        }
        h += total_;
        const uchar *p = buffer_;
        size_t left = buffered_;
        for (; left >= 8; p += 8, left -= 8) {
            h ^= round64(0, qFromLittleEndian<quint64>(p));
            h = rotl(h, 27) * p1 + p4;
        }
        if (left >= 4) {
            h ^= quint64(qFromLittleEndian<quint32>(p)) * p1;
            h = rotl(h, 23) * p2 + p3;
            p += 4;
            left -= 4;
        }
        for (; left > 0; ++p, --left) {
            h ^= quint64(*p) * p5;
            h = rotl(h, 11) * p1;
        }
        h ^= h >> 33;
        h *= p2;
        h ^= h >> 29;
        h *= p3;
        h ^= h >> 32;
        return h;
    }

private:
    void consume(const uchar *p)
    {
        v1_ = round64(v1_, qFromLittleEndian<quint64>(p));
        v2_ = round64(v2_, qFromLittleEndian<quint64>(p + 8));
        v3_ = round64(v3_, qFromLittleEndian<quint64>(p + 16));
        v4_ = round64(v4_, qFromLittleEndian<quint64>(p + 24));
    }

    quint64 v1_, v2_, v3_, v4_, seed_;
    quint64 total_ = 0;
    uchar buffer_[32] = {};
    size_t buffered_ = 0;
};

// Lee exactamente `size` octetos desde `offset`; false si hay un error o el fichero se ha
// acortado mientras tanto.
bool readAt(QIODevice &device, qint64 offset, qint64 size, QByteArray &out)
{
    if (!device.seek(offset))
        return false;
    out = device.read(size);
    return out.size() == size;
}

} // namespace

quint64 xxh64(const void *data, size_t size, quint64 seed)
{
    Xxh64State state(seed);
    state.update(data, size);
    return state.digest();
}

std::optional<quint64> quickHash(QIODevice &device)
{
    const qint64 size = device.size();
    Xxh64State state(0);
    const quint64 sizeLe = qToLittleEndian(static_cast<quint64>(size));
    state.update(&sizeLe, sizeof sizeLe);

    QByteArray block;
    if (size <= 2 * quickHashBlock) {
        if (!readAt(device, 0, size, block))
            return std::nullopt;
        state.update(block.constData(), size_t(block.size()));
    } else {
        if (!readAt(device, 0, quickHashBlock, block))
            return std::nullopt;
        state.update(block.constData(), size_t(block.size()));
        if (!readAt(device, size - quickHashBlock, quickHashBlock, block))
            return std::nullopt;
        state.update(block.constData(), size_t(block.size()));
    }
    return state.digest();
}

std::optional<quint64> fullHash(QIODevice &device, const std::atomic<bool> *cancel)
{
    if (!device.seek(0))
        return std::nullopt;
    Xxh64State state(0);
    QByteArray buffer(1 << 20, Qt::Uninitialized);
    qint64 total = 0;
    const qint64 expected = device.size();
    while (total < expected) {
        if (cancel && cancel->load(std::memory_order_relaxed))
            return std::nullopt;
        const qint64 n = device.read(buffer.data(), buffer.size());
        if (n <= 0)
            return std::nullopt; // error, o el fichero se ha acortado mientras se leía
        state.update(buffer.constData(), size_t(n));
        total += n;
    }
    return state.digest();
}

} // namespace libros
