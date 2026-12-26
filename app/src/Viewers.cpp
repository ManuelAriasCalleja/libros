#include "Viewers.hpp"

#include <QCoreApplication>

#include <algorithm>
#include <array>
#include <tuple>

namespace libros {

namespace {

struct FormatInfo {
    const char *format;
    const char *mimeTypes;
    // Los buenos para leerlo, el mejor primero, con el nombre de su programa en Linux y en Windows.
    const char *programs;
};

constexpr const char *comicPrograms = "yacreader cdisplayex mcomix okular evince papers xreader atril sumatrapdf "
                                      "foliate ebook-viewer";
constexpr const char *documentPrograms = "libreoffice soffice swriter winword wordpad ebook-viewer";

const std::array<FormatInfo, 23> &formatTable()
{
    static const std::array<FormatInfo, 23> table { {
        { "epub", "application/epub+zip", "foliate thorium ebook-viewer koreader fbreader sumatrapdf okular" },
        { "mobi", "application/x-mobipocket-ebook", "foliate ebook-viewer koreader fbreader sumatrapdf okular" },
        { "azw3", "application/vnd.amazon.mobi8-ebook application/x-mobi8-ebook application/vnd.amazon.ebook",
            "foliate ebook-viewer koreader sumatrapdf" },
        { "fb2", "application/x-fictionbook+xml application/x-fictionbook text/fb2+xml",
            "foliate ebook-viewer koreader fbreader okular sumatrapdf" },
        // El visor de Calibre no está: convierte el PDF en texto seguido y pierde las páginas.
        { "pdf", "application/pdf application/x-pdf",
            "okular evince papers xreader atril sumatrapdf acrobat acrord32 foxitpdfreader qpdfview sioyek zathura" },
        { "cbz", "application/vnd.comicbook+zip application/x-cbz", comicPrograms },
        { "cbr", "application/vnd.comicbook-rar application/x-cbr", comicPrograms },
        { "cb7", "application/x-cb7", comicPrograms },
        { "djvu", "image/vnd.djvu image/vnd.djvu+multipage image/x-djvu",
            "djview4 djview okular evince papers xreader atril sumatrapdf ebook-viewer" },
        { "ps", "application/postscript", "okular evince papers xreader atril" },
        { "chm", "application/vnd.ms-htmlhelp application/x-chm", "kchmviewer uchmviewer xchm okular hh ebook-viewer" },
        { "lit", "application/x-ms-reader", "ebook-viewer" },
        { "lrf", "application/x-sony-bbeb", "ebook-viewer" },
        { "pdb", "application/ereader application/x-aportisdoc application/vnd.palm", "ebook-viewer fbreader" },
        { "doc", "application/msword", documentPrograms },
        { "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document", documentPrograms },
        { "odt", "application/vnd.oasis.opendocument.text application/vnd.sun.xml.writer", documentPrograms },
        { "rtf", "application/rtf text/rtf", documentPrograms },
        { "html", "text/html application/xhtml+xml", "" },
        { "mht", "application/x-mimearchive multipart/related", "" },
        // Como un libro y no como un texto: con márgenes y la letra del tamaño que se quiera.
        { "txt", "text/plain", "ebook-viewer okular" },
        { "zip", "application/zip application/x-zip-compressed", "" },
        { "rar", "application/vnd.rar application/x-rar application/x-rar-compressed", "" },
    } };
    return table;
}

const FormatInfo *find(const QString &format)
{
    for (const FormatInfo &info : formatTable()) {
        if (format == QLatin1String(info.format))
            return &info;
    }
    return nullptr;
}

QStringList words(const char *text) { return QString::fromLatin1(text).split(QLatin1Char(' '), Qt::SkipEmptyParts); }

// Con estos no se lee: cambian el libro o lo meten en su biblioteca.
bool neverReads(const QString &program)
{
    static const QStringList programs { QStringLiteral("ebook-edit"), QStringLiteral("sigil"),
        QStringLiteral("calibre"), QStringLiteral("calibre-parallel"), QStringLiteral("calibredb") };
    return programs.contains(program);
}

// Los de un procesador de textos.
bool isDocument(const QString &format)
{
    static const QStringList formats { QStringLiteral("doc"), QStringLiteral("docx"), QStringLiteral("odt"),
        QStringLiteral("rtf") };
    return formats.contains(format);
}

enum class Fit { Reader, Other, Unfit };

Fit fitOf(const Viewer &viewer, const QString &format, const QStringList &known)
{
    if (neverReads(viewer.program))
        return Fit::Unfit;
    if (known.contains(viewer.program))
        return Fit::Reader;
    const auto is = [&](const char *category) { return viewer.categories.contains(QLatin1String(category)); };
    if (is("Viewer"))
        return Fit::Reader;
    if (is("WebBrowser"))
        return format == QLatin1String("html") || format == QLatin1String("mht") ? Fit::Reader : Fit::Other;
    if (is("WordProcessor"))
        return isDocument(format) ? Fit::Other : Fit::Unfit;
    if (is("TextEditor"))
        return format == QLatin1String("txt") ? Fit::Other : Fit::Unfit;
    // Los de dibujo, los de escanear y los de programar.
    for (const char *category : { "2DGraphics", "RasterGraphics", "VectorGraphics", "FlowChart", "Scanning",
             "Development", "IDE", "WebDevelopment" }) {
        if (is(category))
            return Fit::Unfit;
    }
    return Fit::Other;
}

// Los que el menú llama de una forma que no dice cuál es.
QString displayName(const Viewer &viewer)
{
    if (viewer.program == QLatin1String("ebook-viewer"))
        return QCoreApplication::translate("Viewers", "Visor de Calibre");
    if (viewer.program == QLatin1String("ebook-edit"))
        return QCoreApplication::translate("Viewers", "Editor de Calibre");
    return viewer.name.isEmpty() ? viewer.program : viewer.name;
}

} // namespace

QList<Viewer> rankViewers(const QString &format, const QList<Viewer> &found)
{
    const FormatInfo *info = find(format);
    const QStringList known = info ? words(info->programs) : QStringList();
    struct Ranked {
        Viewer viewer;
        Fit fit;
        qsizetype place; // en la lista de los buenos
    };
    QList<Ranked> all;
    for (Viewer viewer : found) {
        viewer.name = displayName(viewer);
        const qsizetype place = known.indexOf(viewer.program);
        all.append({ viewer, fitOf(viewer, format, known), place < 0 ? known.size() : place });
    }
    // Lo que el usuario haya puesto en su escritorio manda, pero solo entre los que sirven para leer.
    std::stable_sort(all.begin(), all.end(), [](const Ranked &a, const Ranked &b) {
        const auto key = [](const Ranked &r) {
            return std::make_tuple(r.fit, r.viewer.systemDefault != Viewer::Default::User, r.place,
                r.viewer.systemDefault != Viewer::Default::Distribution);
        };
        const auto left = key(a);
        const auto right = key(b);
        return left != right ? left < right : a.viewer.name.localeAwareCompare(b.viewer.name) < 0;
    });

    const bool onlyUnfit = !all.isEmpty() && all.first().fit == Fit::Unfit;
    QList<Viewer> result;
    for (const Ranked &r : std::as_const(all)) {
        if (r.fit == Fit::Unfit && !onlyUnfit)
            continue;
        // Okular tiene un lanzador por tipo de fichero, todos iguales.
        const bool repeated = std::any_of(result.cbegin(), result.cend(), [&](const Viewer &v) {
            return v.id == r.viewer.id || (v.program == r.viewer.program && v.name == r.viewer.name);
        });
        if (!repeated)
            result.append(r.viewer);
    }
    // «Visor de documentos» se llaman varios.
    QStringList names;
    for (const Viewer &viewer : std::as_const(result))
        names << viewer.name;
    for (Viewer &viewer : result) {
        if (names.count(viewer.name) > 1)
            viewer.name = QStringLiteral("%1 (%2)").arg(viewer.name, viewer.program);
    }
    return result;
}

const Viewer *chooseViewer(const QList<Viewer> &ranked, const QString &chosen)
{
    if (ranked.isEmpty())
        return nullptr;
    const auto it = std::find_if(ranked.cbegin(), ranked.cend(), [&](const Viewer &v) { return v.id == chosen; });
    return it == ranked.cend() ? &ranked.first() : &*it;
}

QStringList mimeTypes(const QString &format)
{
    if (const FormatInfo *info = find(format))
        return words(info->mimeTypes);
    if (format == QLatin1String("7z"))
        return { QStringLiteral("application/x-7z-compressed") };
    if (format == QLatin1String("ace"))
        return { QStringLiteral("application/x-ace") };
    return {};
}

bool opensUndeclared(const QString &program, const QString &format)
{
    static const QStringList formats { QStringLiteral("azw3"), QStringLiteral("fb2"), QStringLiteral("lit"),
        QStringLiteral("lrf"), QStringLiteral("chm"), QStringLiteral("pdb"), QStringLiteral("cbz"),
        QStringLiteral("cbr"), QStringLiteral("cb7") };
    return program == QLatin1String("ebook-viewer") && formats.contains(format);
}

QString readOnlyOption(const QString &program)
{
    // Al abrir un documento para editarlo, LibreOffice deja a su lado un fichero de bloqueo: en la
    // carpeta de los libros no se crea nada (E-11). En modo de lectura no lo hace.
    // El de su web lleva la versión en el nombre («libreoffice25.2»), y el de Snap, el módulo
    // («libreoffice.writer»).
    static const QStringList office { QStringLiteral("soffice"), QStringLiteral("swriter"),
        QStringLiteral("loffice"), QStringLiteral("lowriter") };
    return program.startsWith(QLatin1String("libreoffice")) || office.contains(program) ? QStringLiteral("--view")
                                                                                       : QString();
}

QString programName(const QString &path)
{
    QString name = path.mid(std::max(path.lastIndexOf(QLatin1Char('/')), path.lastIndexOf(QLatin1Char('\\'))) + 1)
                       .toLower();
    if (name.endsWith(QLatin1String(".exe")))
        name.chop(4);
    return name;
}

} // namespace libros
