// libros-cli — línea de órdenes de Libros.

#include "libros/Backups.hpp"
#include "libros/Export.hpp"
#include "libros/Errors.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"
#include "libros/formats/Formats.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTextStream>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace libros;

namespace {

// El manejador de Ctrl+C solo puede tocar esto: pide parar, y el escáner guarda lo leído.
std::atomic<bool> cancelRequested { false };

void onInterrupt(int signal)
{
    cancelRequested = true;
    std::signal(signal, SIG_DFL); // a la segunda, se acaba
}

// Lo que devuelve el programa.
constexpr int exitFailed = 1;
constexpr int exitUnavailable = 2; // no se ha podido mirar alguna colección
constexpr int exitInterrupted = 3;

// Lo que viene de los ficheros no manda órdenes a la consola.
QString shown(QString text)
{
    for (QChar &c : text) {
        if (c.category() == QChar::Other_Control)
            c = QLatin1Char(' ');
    }
    return text;
}

QTextStream &out()
{
    static QTextStream stream(stdout);
    return stream;
}

QTextStream &err()
{
    static QTextStream stream(stderr);
    return stream;
}

bool errIsTerminal()
{
#ifdef Q_OS_WIN
    return GetFileType(GetStdHandle(STD_ERROR_HANDLE)) == FILE_TYPE_CHAR;
#else
    return isatty(STDERR_FILENO);
#endif
}

QString size(qint64 bytes)
{
    const QLocale locale;
    return bytes < 1024 * 1024 ? locale.toString(double(bytes) / 1024, 'f', 0) + QStringLiteral(" KB")
                               : locale.toString(double(bytes) / (1024 * 1024), 'f', 1) + QStringLiteral(" MB");
}

const char usage[] = R"(Órdenes:
  coleccion añadir <carpeta> [nombre]   añade una colección y la escanea
  coleccion listar                      las colecciones y su estado
  coleccion mover <n> <carpeta>         cambia la carpeta de una colección
  coleccion quitar <n>                  la quita del catálogo (no toca los ficheros)
  escanear [n]                          pone al día una colección, o todas
  buscar <texto>                        busca en título, autor, serie, etiquetas...
  ficha <n>                             los datos de un libro
  incidencias [n]                       lo que no se ha podido leer
  duplicados                            ficheros idénticos
  estado                                totales del catálogo
  comprobar                             integridad del catálogo
  exportar <fichero.csv|.json> [texto]  los libros que coinciden, o todos
  copias                                las copias de seguridad del catálogo
  copias hacer                          hace una ahora
  copias recuperar <fichero>            pone una en el lugar del catálogo, que se aparta
)";

int fail(const QString &message)
{
    err() << message << Qt::endl;
    return exitFailed;
}

qint64 toId(const QString &text)
{
    bool ok = false;
    const qint64 id = text.toLongLong(&ok);
    if (!ok)
        throw Error(QStringLiteral("«%1» no es un número.").arg(text));
    return id;
}

// «añadir» y «anadir»: sin tildes ni eñes, para que dé igual cómo las escriba la consola.
QString actionOf(const QStringList &args) { return fold(args.value(1)); }

int scanOne(Store &store, const ReaderRegistry &readers, const Collection &collection)
{
    out() << QStringLiteral("«%1» (%2)").arg(shown(collection.name), shown(collection.root)) << Qt::endl;
    const bool showProgress = errIsTerminal();
    const auto progress = [&](const ScanProgress &p) {
        if (!showProgress)
            return;
        QString text;
        switch (p.stage) {
        case ScanProgress::Stage::Walking:
            text = QStringLiteral("Recorriendo carpetas: %1 libros").arg(p.done);
            break;
        case ScanProgress::Stage::Matching:
            text = QStringLiteral("Buscando movidos: %1 de %2").arg(p.done).arg(p.total);
            break;
        case ScanProgress::Stage::Reading:
            text = QStringLiteral("Leyendo: %1 de %2").arg(p.done).arg(p.total);
            break;
        case ScanProgress::Stage::Hashing:
            text = QStringLiteral("Comprobando duplicados: %1 de %2").arg(p.done).arg(p.total);
            break;
        }
        err() << "\r\x1b[K  " << text << Qt::flush;
    };
    Scanner scanner(store, readers);
    const ScanSummary s = scanner.scan(collection.id, &cancelRequested, progress);
    if (showProgress)
        err() << "\r\x1b[K" << Qt::flush;

    if (s.busy) {
        out() << QStringLiteral("  Otro programa está poniendo al día esta colección.") << Qt::endl;
        return exitUnavailable;
    }
    if (!s.available) {
        out() << QStringLiteral("  No se encuentra la carpeta. Sus libros siguen en el catálogo.") << Qt::endl;
        return exitUnavailable;
    }
    out() << QStringLiteral("  %1 libros en la carpeta: %2 nuevos, %3 cambiados, %4 movidos, %5 desaparecidos")
                 .arg(s.seen)
                 .arg(s.added)
                 .arg(s.updated)
                 .arg(s.moved)
                 .arg(s.missing)
          << Qt::endl;
    if (s.unreadable > 0)
        out() << QStringLiteral("  No se han podido leer %1 libros. Ver «incidencias %2».")
                     .arg(s.unreadable)
                     .arg(collection.id)
              << Qt::endl;
    out() << QStringLiteral("  %1 s").arg(double(s.elapsedMs) / 1000, 0, 'f', 2);
    if (const qint64 read = s.added + s.updated; read > 0 && s.elapsedMs > 0)
        out() << QStringLiteral(", %1 ficheros por segundo").arg(read * 1000 / s.elapsedMs);
    out() << Qt::endl;
    if (s.cancelled)
        out() << QStringLiteral("  Escaneo interrumpido: lo leído está guardado y el próximo seguirá desde aquí.")
              << Qt::endl;
    return s.cancelled ? exitInterrupted : 0;
}

Collection needCollection(Store &store, const QString &text)
{
    const auto collection = store.collection(toId(text));
    if (!collection)
        throw Error(QStringLiteral("No hay ninguna colección con el número %1.").arg(text));
    return *collection;
}

// Qué se puede pedir, y con cuántos argumentos: se mira antes de abrir nada.
bool isValidCommand(const QStringList &args)
{
    struct Command {
        const char *name;
        const char *action; // nulo: no tiene
        qsizetype least, most; // argumentos, sin contar la orden ni la acción
    };
    static const Command commands[] {
        { "coleccion", "anadir", 1, 2 },
        { "coleccion", "listar", 0, 0 },
        { "coleccion", "mover", 2, 2 },
        { "coleccion", "quitar", 1, 1 },
        { "escanear", nullptr, 0, 1 },
        { "buscar", nullptr, 0, 1000 },
        { "ficha", nullptr, 1, 1 },
        { "incidencias", nullptr, 0, 1 },
        { "duplicados", nullptr, 0, 0 },
        { "estado", nullptr, 0, 0 },
        { "comprobar", nullptr, 0, 0 },
        { "exportar", nullptr, 1, 1000 },
        { "copias", "hacer", 0, 0 },
        { "copias", "recuperar", 1, 1 },
        { "copias", "", 0, 0 },
    };
    return std::any_of(std::begin(commands), std::end(commands), [&](const Command &c) {
        const bool hasAction = c.action && *c.action;
        if (args.value(0) != QLatin1String(c.name) || (hasAction && actionOf(args) != QLatin1String(c.action)))
            return false;
        const qsizetype count = args.size() - (hasAction ? 2 : 1);
        return count >= c.least && count <= c.most;
    });
}

int collectionCommand(Store &store, const ReaderRegistry &readers, const QStringList &args, bool scan)
{
    const QString action = actionOf(args);
    if (action == QLatin1String("anadir")) {
        const Collection c = store.addCollection(args.value(3), args[2]);
        return scan ? scanOne(store, readers, c) : 0;
    }
    if (action == QLatin1String("mover")) {
        const Collection c = needCollection(store, args[2]);
        store.setCollectionRoot(c.id, args[3]);
        return scan ? scanOne(store, readers, *store.collection(c.id)) : 0;
    }
    if (action == QLatin1String("quitar")) {
        const Collection c = needCollection(store, args[2]);
        store.removeCollection(c.id);
        out() << QStringLiteral("«%1» ya no está en el catálogo. Los ficheros siguen donde estaban.").arg(shown(c.name))
              << Qt::endl;
        return 0;
    }
    const QList<Collection> all = store.collections();
    for (const Collection &c : all) {
        out() << QStringLiteral("%1").arg(c.id, 4) << QStringLiteral("  ") << shown(c.name) << QStringLiteral("  ") << shown(c.root)
              << (c.available ? QString() : QStringLiteral("  (no disponible)")) << Qt::endl;
    }
    return 0;
}

int searchCommand(Store &store, const QString &text, SortOrder order, int limit)
{
    SearchQuery query;
    query.text = text;
    query.order = order;
    query.limit = limit;
    QElapsedTimer timer;
    timer.start();
    const SearchResult result = search(store, query);
    const double ms = double(timer.nsecsElapsed()) / 1e6;
    for (const SearchRow &row : result.rows) {
        QString line = QStringLiteral("%1").arg(row.workId, 6) + QStringLiteral("  ") + row.title;
        if (!row.authors.isEmpty())
            line += QStringLiteral(" — ") + row.authors;
        if (!row.series.isEmpty()) {
            line += QStringLiteral(" [") + row.series
                + (row.seriesIndex ? QLatin1Char(' ') + plainNumber(*row.seriesIndex) : QString()) + QLatin1Char(']');
        }
        line += QStringLiteral("  (%1)").arg(row.formats);
        out() << shown(line) << Qt::endl << QStringLiteral("          en ") << shown(row.location);
        if (row.copies > 1)
            out() << QStringLiteral(" y %1 sitios más").arg(row.copies - 1);
        out() << Qt::endl;
    }
    out() << QStringLiteral("%1 libros, %2 ms").arg(result.total).arg(ms, 0, 'f', 1) << Qt::endl;
    return 0;
}

int bookCommand(Store &store, qint64 id)
{
    const auto book = store.book(id);
    if (!book)
        return fail(QStringLiteral("No hay ningún libro con ese número."));
    const auto line = [](const char *label, const QString &value) {
        if (!value.isEmpty())
            out() << QString::fromUtf8(label) << ": " << shown(value) << Qt::endl;
    };
    line("Título", book->title);
    line("Autores", book->authors.join(QStringLiteral(", ")));
    if (!book->series.isEmpty())
        line("Serie",
            book->series + (book->seriesIndex ? QStringLiteral(", n.º ") + plainNumber(*book->seriesIndex) : QString()));
    line("Idioma", book->language);
    line("Editorial", book->publisher);
    line("Fecha", book->date);
    line("ISBN", book->isbn);
    if (book->rating)
        line("Valoración", QStringLiteral("%1 de 10").arg(*book->rating));
    line("Contiene", book->contents.join(QStringLiteral(" · ")));
    line("Etiquetas", book->tags.join(QStringLiteral(", ")));
    if (book->incomplete)
        line("Datos", QStringLiteral("incompletos (deducidos del nombre del fichero)"));
    line("Descripción", book->description);
    for (const FileView &f : std::as_const(book->files))
        out() << QStringLiteral("  ") << f.format << QStringLiteral("  ") << size(f.size) << QStringLiteral("  ") << f.state
              << QStringLiteral("  ") << shown(f.collection) << QStringLiteral(": ") << shown(f.path) << Qt::endl;
    return 0;
}

std::optional<SortOrder> orderFrom(const QString &name)
{
    static const QHash<QString, SortOrder> orders { { QStringLiteral("titulo"), SortOrder::Title },
        { QStringLiteral("autor"), SortOrder::Author }, { QStringLiteral("serie"), SortOrder::Series },
        { QStringLiteral("fecha"), SortOrder::Published }, { QStringLiteral("alta"), SortOrder::Added } };
    const auto it = orders.constFind(name);
    return it == orders.constEnd() ? std::nullopt : std::optional(*it);
}

std::optional<int> limitFrom(const QString &text)
{
    bool ok = false;
    const int limit = text.toInt(&ok);
    return ok && limit >= 0 ? std::optional(limit) : std::nullopt;
}

int runCommand(Store &store, const ReaderRegistry &readers, const QStringList &args, const QCommandLineParser &parser)
{
    const QString command = args.first();
    const bool scan = !parser.isSet(QStringLiteral("sin-escanear"));
    if (command == QLatin1String("coleccion"))
        return collectionCommand(store, readers, args, scan);
    if (command == QLatin1String("escanear")) {
        int code = 0;
        const QList<Collection> all = args.size() > 1 ? QList<Collection> { needCollection(store, args[1]) }
                                                      : store.collections();
        for (const Collection &c : all) {
            code = std::max(code, scanOne(store, readers, c));
            if (cancelRequested)
                break;
        }
        return code;
    }
    if (command == QLatin1String("buscar")) {
        return searchCommand(store, args.mid(1).join(QLatin1Char(' ')), *orderFrom(parser.value(QStringLiteral("orden"))),
            *limitFrom(parser.value(QStringLiteral("limite"))));
    }
    if (command == QLatin1String("ficha"))
        return bookCommand(store, toId(args[1]));
    if (command == QLatin1String("incidencias")) {
        const QList<Issue> issues = store.issues(args.size() > 1 ? std::optional(needCollection(store, args[1]).id) : std::nullopt);
        for (const Issue &issue : issues)
            out() << issueText(issue.type) << QStringLiteral(": ") << shown(issue.path)
                  << (issue.details.isEmpty() ? QString() : QStringLiteral("  [") + shown(issue.details) + QLatin1Char(']')) << Qt::endl;
        out() << QStringLiteral("%1 incidencias").arg(issues.size()) << Qt::endl;
        return 0;
    }
    if (command == QLatin1String("duplicados")) {
        const QList<QList<FileView>> groups = store.exactDuplicates();
        for (const QList<FileView> &group : groups) {
            for (const FileView &f : group)
                out() << shown(f.collection) << QStringLiteral(": ") << shown(f.path) << Qt::endl;
            out() << Qt::endl;
        }
        out() << QStringLiteral("%1 grupos de ficheros idénticos").arg(groups.size()) << Qt::endl;
        return 0;
    }
    if (command == QLatin1String("estado")) {
        const CatalogTotals t = store.totals();
        out() << QStringLiteral("%1 libros, %2 ficheros, %3 autores\n"
                                "%4 con datos incompletos, %5 desaparecidos, %6 copias repetidas, %7 incidencias")
                     .arg(t.works)
                     .arg(t.files)
                     .arg(t.authors)
                     .arg(t.incomplete)
                     .arg(t.missing)
                     .arg(t.duplicateFiles)
                     .arg(t.issues)
              << Qt::endl;
        return 0;
    }
    if (command == QLatin1String("comprobar")) {
        const QStringList problems = store.integrityProblems();
        for (const QString &problem : problems)
            out() << problem << Qt::endl;
        out() << (problems.isEmpty() ? QStringLiteral("El catálogo está bien.")
                                     : QStringLiteral("El catálogo tiene problemas."))
              << Qt::endl;
        return problems.isEmpty() ? 0 : 1;
    }
    if (command == QLatin1String("exportar")) {
        const bool json = args[1].endsWith(QLatin1String(".json"), Qt::CaseInsensitive);
        SearchQuery query;
        query.text = args.mid(2).join(QLatin1Char(' '));
        const std::optional<int> books = exportBooks(store, searchIds(store, query), QFileInfo(args[1]).absoluteFilePath(),
            json ? ExportFormat::Json : ExportFormat::Csv, QLatin1Char(';'), &cancelRequested);
        if (!books)
            return fail(QStringLiteral("Cancelado."));
        out() << QStringLiteral("%1 libros exportados").arg(*books) << Qt::endl;
        return 0;
    }
    Backups backups(store.path());
    if (actionOf(args) == QLatin1String("hacer")) {
        const QString path = backups.make(store, QDateTime::currentDateTimeUtc(), &cancelRequested);
        if (path.isEmpty())
            return fail(QStringLiteral("No se ha hecho: se ha cancelado, o la está haciendo otro programa."));
        out() << path << Qt::endl;
        return 0;
    }
    const QList<Backup> all = backups.list();
    for (const Backup &b : all)
        out() << QLocale().toString(b.when.toLocalTime(), QLocale::ShortFormat) << QStringLiteral("  ") << size(b.bytes)
              << QStringLiteral("  ") << b.path << Qt::endl;
    out() << QStringLiteral("%1 copias").arg(all.size()) << Qt::endl;
    return 0;
}

// Lo escrito ha llegado: con el disco lleno, o si quien lo leía se ha ido, no.
bool outputWritten()
{
    out().flush();
    return out().status() == QTextStream::Ok && std::fflush(stdout) == 0 && !std::ferror(stdout);
}

#ifdef Q_OS_WIN
// La consola, como estaba al acabar.
struct Utf8Console {
    const UINT before = GetConsoleOutputCP();
    Utf8Console() { SetConsoleOutputCP(CP_UTF8); }
    ~Utf8Console()
    {
        out().flush();
        err().flush();
        SetConsoleOutputCP(before);
    }
};
#endif

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("libros"));
    QCoreApplication::setApplicationVersion(QStringLiteral(LIBROS_VERSION));
#ifdef Q_OS_WIN
    const Utf8Console console;
#endif
    std::signal(SIGINT, onInterrupt);
    std::signal(SIGTERM, onInterrupt);

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("Libros: cataloga colecciones de libros electrónicos sin modificar los ficheros.\n\n")
        + QString::fromUtf8(usage));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({ QStringLiteral("catalogo"), QStringLiteral("Fichero del catálogo."), QStringLiteral("ruta"),
        Store::defaultPath() });
    parser.addOption({ QStringLiteral("sin-escanear"), QStringLiteral("No escanear al añadir o mover.") });
    parser.addOption({ QStringLiteral("limite"), QStringLiteral("Cuántos resultados mostrar."), QStringLiteral("n"),
        QStringLiteral("20") });
    parser.addOption({ QStringLiteral("orden"), QStringLiteral("titulo, autor, serie, fecha o alta."),
        QStringLiteral("campo"), QStringLiteral("titulo") });
    parser.addPositionalArgument(QStringLiteral("orden"), QStringLiteral("Lo que hay que hacer."));
    parser.process(app);
    const QStringList args = parser.positionalArguments();
    if (!isValidCommand(args))
        return fail(QString::fromUtf8(usage));
    if (!orderFrom(parser.value(QStringLiteral("orden"))))
        return fail(QStringLiteral("El orden puede ser: titulo, autor, serie, fecha o alta."));
    if (!limitFrom(parser.value(QStringLiteral("limite"))))
        return fail(QStringLiteral("«limite» tiene que ser un número."));
    const QString catalog = parser.value(QStringLiteral("catalogo"));

    try {
        ReaderRegistry readers;
        formats::registerAllFormats(readers);
        // Con el catálogo cerrado, que es el que se va a cambiar.
        if (args[0] == QLatin1String("copias") && actionOf(args) == QLatin1String("recuperar")) {
            const QString aside = Backups(catalog).restore(args[2]);
            out() << QStringLiteral("Copia recuperada.") << Qt::endl;
            if (!aside.isEmpty())
                out() << QStringLiteral("El catálogo de antes está en %1").arg(aside) << Qt::endl;
            return 0;
        }
        // Un catálogo nuevo se hace al añadir la primera colección, no por equivocarse de ruta.
        const bool creates = args[0] == QLatin1String("coleccion") && actionOf(args) == QLatin1String("anadir");
        if (!creates && !QFileInfo::exists(catalog))
            return fail(QStringLiteral("No hay ningún catálogo en «%1».").arg(catalog));
        const auto store = Store::open(catalog);
        const int code = runCommand(*store, readers, args, parser);
        if (code == 0 && !outputWritten())
            return fail(QStringLiteral("No se ha podido escribir todo el resultado."));
        return code;
    } catch (const Error &e) {
        err() << e.message() << Qt::endl;
        if (!e.details().isEmpty() && qEnvironmentVariableIsSet("LIBROS_DETALLES"))
            err() << e.details() << Qt::endl;
        return exitFailed;
    }
}
