#include "PdfInfo.hpp"

#include <QHash>
#include <QList>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>

#include <algorithm>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <zlib.h>

namespace libros::formats {

namespace {

constexpr qint64 maxStream = 32 * 1024 * 1024;
constexpr qint64 maxTotal = 64 * 1024 * 1024; // entre todo lo que se lee de un documento
constexpr int maxDepth = 24;
constexpr int maxSections = 200;

class PdfError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Un valor de PDF, lo justo para lo que se busca.
struct Value {
    enum class Type { Null, Number, Name, String, Reference, Dictionary, Array, Other };
    Type type = Type::Null;
    double number = 0;
    QByteArray text; // nombre o cadena
    int reference = 0;
    QHash<QByteArray, Value> dictionary;
    QList<Value> array;

    const Value &operator[](const char *key) const
    {
        static const Value null;
        const auto it = dictionary.constFind(QByteArray(key));
        return it == dictionary.constEnd() ? null : *it;
    }
    qint64 integer(qint64 fallback = 0) const
    {
        return type == Type::Number && number >= 0 && number < 9e15 ? static_cast<qint64>(number) : fallback;
    }
};

class Parser {
public:
    Parser(const QByteArray &data, qsizetype at)
        : d_(data)
        , at_(at)
    {
    }

    qsizetype position() const { return at_; }

    void skipSpace()
    {
        while (at_ < d_.size()) {
            const char c = d_[at_];
            if (c == '%') {
                while (at_ < d_.size() && d_[at_] != '\n' && d_[at_] != '\r')
                    ++at_;
            } else if (isSpace(c)) {
                ++at_;
            } else {
                break;
            }
        }
    }

    QByteArray word()
    {
        skipSpace();
        const qsizetype start = at_;
        while (at_ < d_.size() && !isSpace(d_[at_]) && !isDelimiter(d_[at_]))
            ++at_;
        return d_.mid(start, at_ - start);
    }

    Value value(int depth = 0)
    {
        if (depth > maxDepth)
            throw PdfError("demasiado anidado");
        skipSpace();
        Value v;
        if (at_ >= d_.size())
            throw PdfError("truncado");
        const char c = d_[at_];
        if (c == '/') {
            ++at_;
            v.type = Value::Type::Name;
            v.text = nameText(word());
        } else if (c == '(') {
            v.type = Value::Type::String;
            v.text = literal();
        } else if (c == '<' && at_ + 1 < d_.size() && d_[at_ + 1] == '<') {
            at_ += 2;
            v.type = Value::Type::Dictionary;
            for (;;) {
                skipSpace();
                if (at_ + 1 < d_.size() && d_[at_] == '>' && d_[at_ + 1] == '>') {
                    at_ += 2;
                    break;
                }
                if (at_ >= d_.size() || d_[at_] != '/')
                    throw PdfError("diccionario estropeado");
                ++at_;
                const QByteArray key = nameText(word());
                v.dictionary.insert(key, value(depth + 1));
            }
        } else if (c == '<') {
            v.type = Value::Type::String;
            v.text = hexadecimal();
        } else if (c == '[') {
            ++at_;
            v.type = Value::Type::Array;
            for (;;) {
                skipSpace();
                if (at_ >= d_.size())
                    throw PdfError("truncado");
                if (d_[at_] == ']') {
                    ++at_;
                    break;
                }
                v.array.append(value(depth + 1));
            }
        } else if (isDelimiter(c)) {
            throw PdfError("carácter inesperado");
        } else {
            const QByteArray token = word();
            bool number = false;
            v.number = token.toDouble(&number);
            if (!number) {
                v.type = token == "null" ? Value::Type::Null : Value::Type::Other;
                v.text = token;
                return v;
            }
            v.type = Value::Type::Number;
            // «12 0 R» es una referencia.
            const qsizetype back = at_;
            bool generation = false;
            word().toUInt(&generation);
            if (generation && word() == "R" && v.number >= 0 && v.number < 1e9) {
                v.type = Value::Type::Reference;
                v.reference = static_cast<int>(v.number);
            } else {
                at_ = back;
            }
        }
        return v;
    }

private:
    static bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0'; }
    static bool isDelimiter(char c) { return c != '\0' && std::strchr("()<>[]{}/%", c); }

    // «/Tipo#20raro»
    static QByteArray nameText(const QByteArray &raw)
    {
        QByteArray out;
        for (qsizetype i = 0; i < raw.size(); ++i) {
            bool ok = false;
            const int code = raw[i] == '#' ? raw.mid(i + 1, 2).toInt(&ok, 16) : 0;
            if (ok) {
                out += char(code);
                i += 2;
            } else {
                out += raw[i];
            }
        }
        return out;
    }

    QByteArray literal()
    {
        QByteArray out;
        int depth = 0;
        for (; at_ < d_.size(); ++at_) {
            char c = d_[at_];
            if (c == '\\' && at_ + 1 < d_.size()) {
                c = d_[++at_];
                switch (c) {
                case 'n':
                    out += '\n';
                    break;
                case 'r':
                    out += '\r';
                    break;
                case 't':
                    out += '\t';
                    break;
                case 'b':
                case 'f':
                    break;
                case '\r':
                    if (at_ + 1 < d_.size() && d_[at_ + 1] == '\n')
                        ++at_;
                    break;
                case '\n':
                    break;
                default:
                    if (c >= '0' && c <= '7') {
                        int code = 0;
                        int digits = 0;
                        for (; digits < 3 && at_ < d_.size() && d_[at_] >= '0' && d_[at_] <= '7'; ++digits, ++at_)
                            code = code * 8 + (d_[at_] - '0');
                        --at_;
                        out += char(code & 0xFF);
                    } else {
                        out += c;
                    }
                }
                continue;
            }
            if (c == '(' && depth++ == 0)
                continue;
            if (c == ')' && --depth == 0) {
                ++at_;
                return out;
            }
            out += c;
        }
        throw PdfError("cadena sin cerrar");
    }

    QByteArray hexadecimal()
    {
        const qsizetype end = d_.indexOf('>', at_);
        if (end < 0)
            throw PdfError("cadena sin cerrar");
        QByteArray digits;
        for (qsizetype i = at_ + 1; i < end; ++i) {
            if (!isSpace(d_[i]))
                digits += d_[i];
        }
        if (digits.size() % 2)
            digits += '0';
        at_ = end + 1;
        return QByteArray::fromHex(digits);
    }

    const QByteArray &d_;
    qsizetype at_;
};

QString decodeText(const QByteArray &s)
{
    if (s.startsWith("\xFE\xFF"))
        return QStringDecoder(QStringDecoder::Utf16BE)(s.mid(2));
    if (s.startsWith("\xFF\xFE"))
        return QStringDecoder(QStringDecoder::Utf16LE)(s.mid(2));
    if (s.startsWith("\xEF\xBB\xBF"))
        return QString::fromUtf8(s.mid(3));
    // PDFDocEncoding: como Latin-1 salvo estos.
    static const char16_t table[32] { 0x2022, 0x2020, 0x2021, 0x2026, 0x2014, 0x2013, 0x0192, 0x2044, 0x2039, 0x203A,
        0x2212, 0x2030, 0x201E, 0x201C, 0x201D, 0x2018, 0x2019, 0x201A, 0x2122, 0xFB01, 0xFB02, 0x0141, 0x0152, 0x0160,
        0x0178, 0x017D, 0x0131, 0x0142, 0x0153, 0x0161, 0x017E, 0x20 };
    QString out;
    out.reserve(s.size());
    for (const char c : s) {
        const auto byte = static_cast<uchar>(c);
        out += byte >= 0x80 && byte < 0xA0 ? QChar(table[byte - 0x80]) : byte == 0xA0 ? QChar(0x20AC) : QChar(byte);
    }
    return out;
}

class Document {
public:
    explicit Document(QIODevice &device)
        : device_(device)
    {
    }

    PdfInfo info()
    {
        const QByteArray tail = readAt(std::max<qint64>(0, device_.size() - 4096), 4096);
        const qsizetype at = tail.lastIndexOf("startxref");
        if (at < 0)
            throw PdfError("sin índice");
        Parser p(tail, at + 9);
        bool ok = false;
        qint64 next = p.word().toLongLong(&ok);
        if (!ok)
            throw PdfError("índice estropeado");

        // Las secciones del índice, de la más reciente a la más antigua.
        QSet<qint64> visited;
        Value infoReference;
        PdfInfo info;
        while (next > 0 && visited.size() < maxSections && !visited.contains(next)) {
            visited.insert(next);
            const Value trailer = section(next);
            if (trailer["Encrypt"].type != Value::Type::Null)
                info.encrypted = true;
            if (infoReference.type == Value::Type::Null)
                infoReference = trailer["Info"];
            // En los PDF híbridos, parte del índice está en un flujo aparte.
            if (const qint64 hybrid = trailer["XRefStm"].integer(); hybrid > 0 && !visited.contains(hybrid)) {
                visited.insert(hybrid);
                section(hybrid);
            }
            next = trailer["Prev"].integer();
        }
        if (info.encrypted)
            return info;
        const Value dictionary = resolve(infoReference);
        info.title = decodeText(resolve(dictionary["Title"]).text).simplified();
        info.author = decodeText(resolve(dictionary["Author"]).text).simplified();
        return info;
    }

private:
    struct Table {
        // Una parte del índice: `count` objetos desde el `first`.
        int first;
        qint64 count;
        qint64 offset; // en el fichero, si es una tabla; en `data`, si es un flujo
        QByteArray data;
        int widths[3];
    };

    QByteArray readAt(qint64 offset, qint64 maximum)
    {
        if (offset < 0 || offset > device_.size() || !device_.seek(offset))
            throw PdfError("fuera del fichero");
        return device_.read(maximum);
    }

    // Lee una sección del índice, apunta dónde están sus objetos y devuelve su «trailer».
    Value section(qint64 offset)
    {
        QByteArray head = readAt(offset, 64 * 1024);
        Parser start(head, 0);
        const QByteArray first = start.word();
        if (first != "xref")
            return streamSection(offset);

        qsizetype at = start.position();
        qint64 base = offset;
        for (int guard = 0; guard < 100'000; ++guard) {
            Parser p(head, at);
            const QByteArray token = p.word();
            if (token == "trailer") {
                // El diccionario puede quedar partido entre dos lecturas.
                head = readAt(base + p.position(), 64 * 1024);
                return Parser(head, 0).value();
            }
            bool a = false, b = false;
            const int firstObject = token.toInt(&a);
            const qint64 count = p.word().toLongLong(&b);
            if (!a || !b || firstObject < 0 || count < 0 || count > 10'000'000)
                throw PdfError("tabla estropeada");
            p.skipSpace();
            const qint64 entries = base + p.position();
            if (count > 0)
                tables_.append({ firstObject, count, entries, {}, { 0, 0, 0 } });
            // Si lo siguiente ya se ha leído, no se vuelve a leer: puede haber miles de partes vacías.
            const qint64 next = p.position() + count * 20;
            if (next + 4096 < head.size()) {
                at = next;
                continue;
            }
            base = entries + count * 20;
            head = readAt(base, 64 * 1024);
            spend(head.size());
            at = 0;
        }
        throw PdfError("tabla sin final");
    }

    Value streamSection(qint64 offset)
    {
        QByteArray data;
        const Value dictionary = streamAt(offset, data);
        const Value &w = dictionary["W"];
        if (w.array.size() < 3)
            throw PdfError("índice estropeado");
        Table t { 0, 0, 0, data, { 0, 0, 0 } };
        int width = 0;
        for (int i = 0; i < 3; ++i) {
            t.widths[i] = int(w.array[i].integer());
            if (t.widths[i] > 8)
                throw PdfError("índice estropeado");
            width += t.widths[i];
        }
        if (width == 0)
            throw PdfError("índice estropeado");
        QList<qint64> index;
        for (const Value &v : dictionary["Index"].array)
            index << v.integer();
        if (index.size() < 2)
            index = { 0, dictionary["Size"].integer() };
        qint64 at = 0;
        for (qsizetype i = 0; i + 1 < index.size(); i += 2) {
            if (index[i] > 1'000'000'000 || index[i + 1] > 10'000'000)
                throw PdfError("índice estropeado");
            t.first = int(index[i]);
            t.count = index[i + 1];
            t.offset = at;
            tables_.append(t);
            at += t.count * width;
        }
        return dictionary;
    }

    // El objeto de flujo que hay en esa posición: su diccionario y sus datos descomprimidos.
    Value streamAt(qint64 offset, QByteArray &data)
    {
        const QByteArray head = readAt(offset, 64 * 1024);
        Parser p(head, 0);
        p.word();
        p.word();
        if (p.word() != "obj")
            throw PdfError("no es un objeto");
        const Value dictionary = p.value();
        if (p.word() != "stream")
            throw PdfError("no es un flujo");
        qsizetype at = p.position();
        if (at < head.size() && head[at] == '\r')
            ++at;
        if (at < head.size() && head[at] == '\n')
            ++at;
        const Value lengthValue = dictionary["Length"];
        const qint64 length = lengthValue.type == Value::Type::Reference ? resolve(lengthValue).integer()
                                                                         : lengthValue.integer();
        if (length <= 0 || length > maxStream)
            throw PdfError("flujo desmesurado");
        data = readAt(offset + at, length);
        spend(data.size());

        Value filter = dictionary["Filter"];
        if (filter.type == Value::Type::Array)
            filter = filter.array.size() == 1 ? filter.array.first() : Value { Value::Type::Other, 0, {}, 0, {}, {} };
        if (filter.type == Value::Type::Null)
            return dictionary;
        if (filter.text != "FlateDecode")
            throw PdfError("compresión desconocida");
        data = inflated(data);
        spend(data.size());
        Value parameters = dictionary["DecodeParms"];
        if (parameters.type == Value::Type::Array && !parameters.array.isEmpty())
            parameters = parameters.array.first();
        if (parameters["Predictor"].integer(1) >= 10)
            data = unpredicted(data, int(std::clamp<qint64>(parameters["Columns"].integer(1), 1, 100'000)));
        return dictionary;
    }

    // Lo que se lee y se descomprime entre todo: sección a sección no parece mucho, y puede haber cientos.
    void spend(qsizetype bytes)
    {
        spent_ += bytes;
        if (spent_ > maxTotal)
            throw PdfError("desmesurado");
    }

    static QByteArray inflated(const QByteArray &data)
    {
        z_stream s {};
        if (inflateInit(&s) != Z_OK)
            throw PdfError("falta memoria");
        QByteArray out;
        QByteArray chunk(256 * 1024, Qt::Uninitialized);
        s.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.constData()));
        s.avail_in = static_cast<uInt>(data.size());
        int status = Z_OK;
        while (status == Z_OK && out.size() <= maxStream) {
            s.next_out = reinterpret_cast<Bytef *>(chunk.data());
            s.avail_out = static_cast<uInt>(chunk.size());
            status = inflate(&s, Z_NO_FLUSH);
            out.append(chunk.constData(), chunk.size() - qsizetype(s.avail_out));
            if (status == Z_OK && s.avail_in == 0 && s.avail_out != 0)
                break; // truncado: vale lo que haya salido
        }
        inflateEnd(&s);
        if ((status != Z_OK && status != Z_STREAM_END && status != Z_BUF_ERROR) || out.size() > maxStream)
            throw PdfError("flujo estropeado");
        return out;
    }

    // Deshace el filtro de PNG, fila a fila.
    static QByteArray unpredicted(const QByteArray &data, int columns)
    {
        // En su sitio: con filas de un octeto, hacer dos copias por fila costaba medio segundo por flujo.
        const qsizetype rows = data.size() / (1 + columns);
        QByteArray out(rows * columns, Qt::Uninitialized);
        for (qsizetype r = 0; r < rows; ++r) {
            const uchar *in = reinterpret_cast<const uchar *>(data.constData()) + r * (1 + columns);
            uchar *row = reinterpret_cast<uchar *>(out.data()) + r * columns;
            const uchar *previous = r > 0 ? row - columns : nullptr;
            const int type = *in++;
            for (int i = 0; i < columns; ++i) {
                const int left = i > 0 ? row[i - 1] : 0;
                const int up = previous ? previous[i] : 0;
                const int corner = previous && i > 0 ? previous[i - 1] : 0;
                int add = 0;
                switch (type) {
                case 1:
                    add = left;
                    break;
                case 2:
                    add = up;
                    break;
                case 3:
                    add = (left + up) / 2;
                    break;
                case 4: {
                    const int p = left + up - corner;
                    const int pa = std::abs(p - left), pb = std::abs(p - up), pc = std::abs(p - corner);
                    add = pa <= pb && pa <= pc ? left : pb <= pc ? up : corner;
                    break;
                }
                default:
                    break;
                }
                row[i] = uchar((in[i] + add) & 0xFF);
            }
        }
        return out;
    }

    Value resolve(const Value &v, int depth = 0)
    {
        if (v.type != Value::Type::Reference)
            return v;
        if (depth > maxDepth || ++resolved_ > 200)
            throw PdfError("referencias en círculo");
        for (const Table &t : std::as_const(tables_)) {
            if (v.reference < t.first || v.reference >= t.first + t.count)
                continue;
            const qint64 i = v.reference - t.first;
            if (t.data.isNull()) {
                const QByteArray entry = readAt(t.offset + i * 20, 20);
                if (entry.size() < 18 || entry[17] != 'n')
                    continue; // borrado en esta sección; puede estar en otra
                return resolve(objectAt(entry.left(10).toLongLong(), v.reference), depth + 1);
            }
            const int width = t.widths[0] + t.widths[1] + t.widths[2];
            const qint64 at = t.offset + i * width;
            if (at + width > t.data.size())
                continue;
            const auto field = [&](int from, int size) {
                quint64 n = 0;
                for (int k = 0; k < size; ++k)
                    n = n << 8 | static_cast<uchar>(t.data[at + from + k]);
                return n;
            };
            const quint64 type = t.widths[0] == 0 ? 1 : field(0, t.widths[0]);
            const quint64 second = field(t.widths[0], t.widths[1]);
            if (type == 1)
                return resolve(objectAt(qint64(second), v.reference), depth + 1);
            if (type == 2)
                return resolve(objectInStream(int(second), v.reference, depth), depth + 1);
        }
        return {};
    }

    Value objectAt(qint64 offset, int number)
    {
        const QByteArray data = readAt(offset, 64 * 1024);
        Parser p(data, 0);
        bool ok = false;
        const int found = p.word().toInt(&ok);
        p.word();
        if (!ok || found != number || p.word() != "obj")
            throw PdfError("el índice no cuadra");
        return p.value();
    }

    Value objectInStream(int stream, int number, int depth)
    {
        // El flujo que contiene objetos no puede estar dentro de otro.
        for (const Table &t : std::as_const(tables_)) {
            if (stream < t.first || stream >= t.first + t.count || depth > maxDepth)
                continue;
            const qint64 i = stream - t.first;
            qint64 offset = -1;
            if (t.data.isNull()) {
                offset = readAt(t.offset + i * 20, 10).toLongLong();
            } else {
                const int width = t.widths[0] + t.widths[1] + t.widths[2];
                const qint64 at = t.offset + i * width;
                if (at + width > t.data.size())
                    continue;
                if (t.widths[0] && t.data[at + t.widths[0] - 1] != 1)
                    continue;
                offset = 0;
                for (int k = 0; k < t.widths[1]; ++k)
                    offset = offset << 8 | static_cast<uchar>(t.data[at + t.widths[0] + k]);
            }
            QByteArray data;
            const Value dictionary = streamAt(offset, data);
            Parser header(data, 0);
            const qint64 count = std::min<qint64>(dictionary["N"].integer(), 100'000);
            for (qint64 k = 0; k < count; ++k) {
                bool a = false, b = false;
                const int object = header.word().toInt(&a);
                const qint64 at = header.word().toLongLong(&b);
                if (!a || !b)
                    break;
                const qint64 position = dictionary["First"].integer() + at;
                if (object == number && position >= 0 && position < data.size())
                    return Parser(data, position).value();
            }
        }
        return {};
    }

    QIODevice &device_;
    QList<Table> tables_;
    int resolved_ = 0;
    qint64 spent_ = 0;
};

} // namespace

PdfInfo readPdfInfo(QIODevice &device)
{
    try {
        return Document(device).info();
    } catch (const std::exception &) {
        return {};
    }
}

} // namespace libros::formats
