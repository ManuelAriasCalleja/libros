#include "libros/FormatReader.hpp"

#include <QCoreApplication>

#include <array>

namespace libros {

namespace {

struct IssueInfo {
    IssueType type;
    const char *code;
    const char *text;
};

const std::array<IssueInfo, 9> &issueTable()
{
    static const std::array<IssueInfo, 9> table { {
        { IssueType::Empty, "vacio", QT_TRANSLATE_NOOP("Issue", "El fichero está vacío") },
        { IssueType::Corrupt, "corrupto", QT_TRANSLATE_NOOP("Issue", "El fichero está estropeado") },
        { IssueType::Protected, "protegido", QT_TRANSLATE_NOOP("Issue", "El libro está protegido contra copia") },
        { IssueType::WrongFormat, "formato_incorrecto",
            QT_TRANSLATE_NOOP("Issue", "El contenido no corresponde al tipo de fichero") },
        { IssueType::NoPermission, "sin_permiso", QT_TRANSLATE_NOOP("Issue", "No hay permiso para abrir el fichero") },
        { IssueType::ReadError, "error_lectura", QT_TRANSLATE_NOOP("Issue", "El fichero no se puede leer del disco") },
        { IssueType::UnreadableDir, "carpeta_ilegible", QT_TRANSLATE_NOOP("Issue", "No se puede abrir la carpeta") },
        { IssueType::InvalidName, "nombre_invalido", QT_TRANSLATE_NOOP("Issue", "El nombre no es válido") },
        { IssueType::NameClash, "nombre_repetido",
            QT_TRANSLATE_NOOP("Issue", "Hay otro fichero con el mismo nombre, salvo mayúsculas") },
    } };
    return table;
}

} // namespace

QString issueCode(IssueType type)
{
    for (const IssueInfo &info : issueTable()) {
        if (info.type == type)
            return QString::fromLatin1(info.code);
    }
    return {};
}

std::optional<IssueType> issueFromCode(const QString &code)
{
    for (const IssueInfo &info : issueTable()) {
        if (code == QLatin1String(info.code))
            return info.type;
    }
    return std::nullopt;
}

QString issueText(IssueType type)
{
    for (const IssueInfo &info : issueTable()) {
        if (info.type == type)
            return QCoreApplication::translate("Issue", info.text);
    }
    return {};
}

bool isTransient(IssueType type) { return type == IssueType::NoPermission || type == IssueType::ReadError; }

bool isBookFault(IssueType type)
{
    return type == IssueType::Empty || type == IssueType::Corrupt || type == IssueType::Protected
        || type == IssueType::WrongFormat;
}

QByteArray FormatReader::cover(QIODevice &, const QString &) const { return {}; }

void ReaderRegistry::addSource(std::unique_ptr<MetadataSource> source) { sources_.push_back(std::move(source)); }

void ReaderRegistry::add(std::unique_ptr<FormatReader> reader) { readers_.push_back(std::move(reader)); }

const FormatReader *ReaderRegistry::byExtension(const QString &extension) const
{
    for (const auto &reader : readers_) {
        if (reader->extensions().contains(extension))
            return reader.get();
    }
    return nullptr;
}

const FormatReader *ReaderRegistry::byFormat(const QString &format) const
{
    for (const auto &reader : readers_) {
        if (reader->format() == format)
            return reader.get();
    }
    return nullptr;
}

bool ReaderRegistry::knowsExtension(const QString &extension) const { return byExtension(extension) != nullptr; }

const FormatReader *ReaderRegistry::find(const QString &extension, const QByteArray &head) const
{
    const FormatReader *expected = byExtension(extension);
    if (expected && expected->matchesSignature(head))
        return expected;
    for (const auto &reader : readers_) {
        if (reader.get() != expected && reader->recognizes(head))
            return reader.get();
    }
    return nullptr;
}

QString extensionOf(const QString &fileName)
{
    const qsizetype slash = fileName.lastIndexOf(QLatin1Char('/'));
    const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
    if (dot <= slash + 1)
        return {};
    return fileName.mid(dot + 1).toLower();
}

} // namespace libros
