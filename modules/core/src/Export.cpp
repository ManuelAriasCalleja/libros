#include "libros/Export.hpp"

#include "libros/Backups.hpp"
#include "libros/Errors.hpp"
#include "libros/DirectoryWalker.hpp"
#include "libros/Store.hpp"
#include "libros/Values.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStringList>

namespace libros {

namespace {

#ifdef Q_OS_LINUX
constexpr Qt::CaseSensitivity pathCase = Qt::CaseSensitive;
#else
constexpr Qt::CaseSensitivity pathCase = Qt::CaseInsensitive;
#endif

bool isInside(const QString &path, const QString &folder)
{
    const QString root = folder.endsWith(QLatin1Char('/')) ? folder : folder + QLatin1Char('/');
    return path.compare(folder, pathCase) == 0 || path.startsWith(root, pathCase);
}

// La misma carpeta puede tener dos rutas: montada en otro sitio, o con otras mayúsculas en un disco de
// Windows. Se mira qué carpeta es, subiendo desde `folder`.
bool isSameOrInside(const QString &folder, const QString &root)
{
    const FolderIdentity wanted = folderIdentity(root);
    if (wanted == FolderIdentity())
        return false;
    for (QString at = folder;;) {
        if (folderIdentity(at) == wanted)
            return true;
        const QString parent = QFileInfo(at).path();
        if (parent == at || parent.isEmpty())
            return false;
        at = parent;
    }
}

// Las carpetas de libros no se tocan nunca, y el catálogo no se puede pisar.
void checkDestination(Store &store, const QString &catalog, const QString &path)
{
    // Y el propio fichero, un enlace: lo que se escribe es aquello a lo que apunta, aunque aún no exista.
    QFileInfo info(path);
    for (int i = 0; i < 40 && info.isSymLink(); ++i)
        info = QFileInfo(info.symLinkTarget());
    // La carpeta puede ser un enlace a una colección.
    const QString real = QFileInfo(info.absolutePath()).canonicalFilePath();
    if (real.isEmpty() || info.isSymLink())
        throw Error(QCoreApplication::translate("Export", "La carpeta en la que quieres guardar no existe."), path);
    const QString linked = info.canonicalFilePath();
    const QString target = linked.isEmpty() ? real + QLatin1Char('/') + info.fileName() : linked;
    const QList<Collection> collections = store.collections();
    for (const Collection &c : collections) {
        const QString root = QFileInfo(c.root).canonicalFilePath();
        if (isInside(target, QDir::cleanPath(c.root)) || (!root.isEmpty() && (isInside(target, root) || isSameOrInside(real, root))))
            throw Error(QCoreApplication::translate("Export", "Ahí están los libros de «%1», y el programa no escribe en las carpetas de libros. Elige otra "
                           "carpeta.").arg(c.name), target);
    }
    const QString own = QFileInfo(catalog).canonicalFilePath();
    const QString backups = QFileInfo(Backups(catalog).folder()).canonicalFilePath();
    const FolderIdentity catalogFile = folderIdentity(catalog);
    const bool isCatalog = !own.isEmpty()
        && (target.startsWith(own, pathCase) || (!linked.isEmpty() && catalogFile != FolderIdentity() && folderIdentity(target) == catalogFile));
    if (isCatalog || (!backups.isEmpty() && isInside(target, backups)))
        throw Error(QCoreApplication::translate("Export", "Ahí está el catálogo del programa. Elige otra carpeta."), target);
}

QString csvField(QString value, QChar separator, bool written)
{
    // Las hojas de cálculo ejecutan lo que empieza así, y un título puede venir de cualquier sitio.
    static const QString dangerous = QStringLiteral("=+-@\t\r");
    if (written && !value.isEmpty() && dangerous.contains(value.front()))
        value.prepend(QLatin1Char('\''));
    value.removeIf([](QChar c) { return c.category() == QChar::Other_Control && c != QLatin1Char('\n') && c != QLatin1Char('\t') && c != QLatin1Char('\r'); });
    // Las comillas, también donde no hacen falta: hay programas que parten por otros separadores.
    if (written || value.contains(separator)) {
        value.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        value = QLatin1Char('"') + value + QLatin1Char('"');
    }
    return value;
}

// «2», «2,5»: con la coma o el punto que entienda la hoja de cálculo.
QString number(std::optional<double> n, QChar separator)
{
    if (!n)
        return {};
    QString s = plainNumber(*n);
    if (separator == QLatin1Char(';'))
        s.replace(QLatin1Char('.'), QLatin1Char(','));
    return s;
}

QByteArray csvLine(const QStringList &fields, QChar separator)
{
    return fields.join(separator).toUtf8() + "\r\n";
}

QByteArray csvHeader(QChar separator)
{
    QStringList names { QCoreApplication::translate("Export", "Título"), QCoreApplication::translate("Export", "Autores"), QCoreApplication::translate("Export", "Serie"), QCoreApplication::translate("Export", "Número"), QCoreApplication::translate("Export", "Idioma"), QCoreApplication::translate("Export", "Editorial"), QCoreApplication::translate("Export", "Fecha"),
        QCoreApplication::translate("Export", "ISBN"), QCoreApplication::translate("Export", "Etiquetas"), QCoreApplication::translate("Export", "Valoración"), QCoreApplication::translate("Export", "Formatos"), QCoreApplication::translate("Export", "Colecciones"), QCoreApplication::translate("Export", "Ficheros"),
        QCoreApplication::translate("Export", "Datos incompletos") };
    for (QString &name : names)
        name = csvField(name, separator, true);
    return csvLine(names, separator);
}

QByteArray csvBook(const BookView &b, QChar separator)
{
    QStringList formats, collections, paths;
    for (const FileView &f : b.files) {
        if (!formats.contains(f.format))
            formats << f.format;
        if (!collections.contains(f.collection))
            collections << f.collection;
        paths << f.path;
    }
    const auto text = [&](const QString &s) { return csvField(s, separator, true); };
    const auto list = [&](const QStringList &s) { return csvField(s.join(QStringLiteral(" | ")), separator, true); };
    return csvLine({ text(b.title), list(b.authors), text(b.series), csvField(number(b.seriesIndex, separator), separator, false),
                       text(b.language), text(b.publisher), text(b.date), text(b.isbn), list(b.tags),
                       b.rating ? QString::number(*b.rating) : QString(), list(formats), list(collections), list(paths),
                       b.incomplete ? QCoreApplication::translate("Export", "Sí") : QCoreApplication::translate("Export", "No") },
        separator);
}

// Los nombres de los campos no se traducen: quien lo lea con un programa los necesita fijos.
QByteArray jsonBook(const BookView &b)
{
    QJsonObject o;
    o[QStringLiteral("titulo")] = b.title;
    o[QStringLiteral("autores")] = QJsonArray::fromStringList(b.authors);
    if (!b.series.isEmpty())
        o[QStringLiteral("serie")] = b.series;
    if (b.seriesIndex)
        o[QStringLiteral("numero")] = *b.seriesIndex;
    const std::pair<QString, QString> texts[] { { QStringLiteral("idioma"), b.language },
        { QStringLiteral("editorial"), b.publisher }, { QStringLiteral("fecha"), b.date },
        { QStringLiteral("isbn"), b.isbn }, { QStringLiteral("descripcion"), b.description } };
    for (const auto &[key, value] : texts) {
        if (!value.isEmpty())
            o[key] = value;
    }
    if (!b.tags.isEmpty())
        o[QStringLiteral("etiquetas")] = QJsonArray::fromStringList(b.tags);
    if (!b.contents.isEmpty())
        o[QStringLiteral("contiene")] = QJsonArray::fromStringList(b.contents);
    if (b.rating)
        o[QStringLiteral("valoracion")] = *b.rating;
    o[QStringLiteral("datos_incompletos")] = b.incomplete;
    QJsonArray files;
    for (const FileView &f : b.files)
        files.append(QJsonObject { { QStringLiteral("coleccion"), f.collection }, { QStringLiteral("ruta"), f.path },
            { QStringLiteral("formato"), f.format }, { QStringLiteral("tamano"), f.size },
            { QStringLiteral("estado"), f.state } });
    o[QStringLiteral("ficheros")] = files;
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

} // namespace

std::optional<int> exportBooks(Store &store, const QList<qint64> &workIds, const QString &path, ExportFormat format,
    QChar separator, const std::atomic<bool> *cancel)
{
    checkDestination(store, store.path(), path);
    QSaveFile file(path);
    const auto cannotWrite = [&] {
        return Error(QCoreApplication::translate("Export", "No se ha podido guardar el fichero. Comprueba que tienes permiso para escribir en esa carpeta y que "
                        "queda sitio en el disco."),
            file.errorString());
    };
    if (!file.open(QIODevice::WriteOnly))
        throw cannotWrite();
    int written = 0;
    // Con la marca de orden de octetos, las hojas de cálculo saben que es UTF-8.
    file.write(format == ExportFormat::Csv ? "\xEF\xBB\xBF" + csvHeader(separator) : QByteArray("["));
    for (const qint64 id : workIds) {
        if (cancel && *cancel) {
            file.cancelWriting();
            return std::nullopt;
        }
        const std::optional<BookView> book = store.book(id, BookDetail::DataOnly);
        if (!book)
            continue; // se ha quitado mientras tanto
        if (format == ExportFormat::Csv)
            file.write(csvBook(*book, separator));
        else
            file.write((written > 0 ? ",\n" : "\n") + jsonBook(*book));
        if (file.error() != QFileDevice::NoError)
            throw cannotWrite();
        ++written;
    }
    if (format == ExportFormat::Json)
        file.write("\n]\n");
    if (!file.commit())
        throw cannotWrite();
    return written;
}

} // namespace libros
