// libros-cli — línea de órdenes de Libros.

#include "libros/Backups.hpp"
#include "libros/Export.hpp"
#include "libros/Errors.hpp"
#include "libros/Scanner.hpp"
#include "libros/Search.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"
#include "libros/formats/Formats.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QTextStream>

#include <atomic>
#include <csignal>
#include <cstdio>

#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

using namespace libros;

namespace {

// El manejador de Ctrl+C solo puede tocar esto: pide parar, y el escáner guarda lo leído.
std::atomic<bool> cancelRequested { false };

void onInterrupt(int) { cancelRequested = true; }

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
    return 1;
}

qint64 toId(const QString &text)
{
    bool ok = false;
    const qint64 id = text.toLongLong(&ok);
    if (!ok)
        throw Error(QStringLiteral("«%1» no es un número.").arg(text));
    return id;
}

int scanOne(Store &store, const ReaderRegistry &readers, const Collection &collection)
{
    out() << QStringLiteral("«%1» (%2)").arg(collection.name, collection.root) << Qt::endl;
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

    if (!s.available) {
        out() << QStringLiteral("  No se encuentra la carpeta. Sus libros siguen en el catálogo.") << Qt::endl;
        return 2;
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
    return 0;
}

Collection needCollection(Store &store, const QString &text)
{
    const auto collection = store.collection(toId(text));
    if (!collection)
        throw Error(QStringLiteral("No hay ninguna colección con el número %1.").arg(text));
    return *collection;
}

int collectionCommand(Store &store, const ReaderRegistry &readers, const QStringList &args, bool scan)
{
    // Sin tildes ni eñes, para que dé igual cómo las escriba la consola.
    const QString action = fold(args.value(1));
    if (action == QLatin1String("anadir") && args.size() >= 3) {
        const Collection c = store.addCollection(args.value(3), args[2]);
        return scan ? scanOne(store, readers, c) : 0;
    }
    if (action == QLatin1String("listar")) {
        const QList<Collection> all = store.collections();
        for (const Collection &c : all) {
            out() << QStringLiteral("%1  %2  %3%4")
                         .arg(c.id, 4)
                         .arg(c.name, c.root, c.available ? QString() : QStringLiteral("  (no disponible)"))
                  << Qt::endl;
        }
        return 0;
    }
    if (action == QLatin1String("mover") && args.size() == 4) {
        const Collection c = needCollection(store, args[2]);
        store.setCollectionRoot(c.id, args[3]);
        return scan ? scanOne(store, readers, *store.collection(c.id)) : 0;
    }
    if (action == QLatin1String("quitar") && args.size() == 3) {
        const Collection c = needCollection(store, args[2]);
        store.removeCollection(c.id);
        out() << QStringLiteral("«%1» ya no está en el catálogo. Los ficheros siguen donde estaban.").arg(c.name)
              << Qt::endl;
        return 0;
    }
    return fail(QString::fromUtf8(usage));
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
        QString line = QStringLiteral("%1  %2").arg(row.workId, 6).arg(row.title);
        if (!row.authors.isEmpty())
            line += QStringLiteral(" — %1").arg(row.authors);
        if (!row.series.isEmpty()) {
            line += QStringLiteral(" [%1%2]").arg(
                row.series, row.seriesIndex ? QStringLiteral(" %1").arg(*row.seriesIndex) : QString());
        }
        line += QStringLiteral("  (%1)").arg(row.formats);
        out() << line << Qt::endl << QStringLiteral("          en %1").arg(row.location);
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
            out() << QString::fromUtf8(label) << ": " << value << Qt::endl;
    };
    line("Título", book->title);
    line("Autores", book->authors.join(QStringLiteral(", ")));
    if (!book->series.isEmpty())
        line("Serie",
            book->seriesIndex ? QStringLiteral("%1, n.º %2").arg(book->series).arg(*book->seriesIndex)
                              : book->series);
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
        out() << QStringLiteral("  %1  %2  %3  %4: %5").arg(f.format, size(f.size), f.state, f.collection, f.path)
              << Qt::endl;
    return 0;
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
        static const QHash<QString, SortOrder> orders { { QStringLiteral("titulo"), SortOrder::Title },
            { QStringLiteral("autor"), SortOrder::Author }, { QStringLiteral("serie"), SortOrder::Series },
            { QStringLiteral("fecha"), SortOrder::Published }, { QStringLiteral("alta"), SortOrder::Added } };
        const QString order = parser.value(QStringLiteral("orden"));
        if (!orders.contains(order))
            return fail(QStringLiteral("El orden puede ser: titulo, autor, serie, fecha o alta."));
        return searchCommand(
            store, args.mid(1).join(QLatin1Char(' ')), orders.value(order), parser.value(QStringLiteral("limite")).toInt());
    }
    if (command == QLatin1String("ficha") && args.size() == 2)
        return bookCommand(store, toId(args[1]));
    if (command == QLatin1String("incidencias")) {
        const QList<Issue> issues = store.issues(args.size() > 1 ? std::optional(toId(args[1])) : std::nullopt);
        for (const Issue &issue : issues)
            out() << QStringLiteral("%1: %2").arg(issueText(issue.type), issue.path)
                  << (issue.details.isEmpty() ? QString() : QStringLiteral("  [%1]").arg(issue.details)) << Qt::endl;
        out() << QStringLiteral("%1 incidencias").arg(issues.size()) << Qt::endl;
        return 0;
    }
    if (command == QLatin1String("duplicados")) {
        const QList<QList<FileView>> groups = store.exactDuplicates();
        for (const QList<FileView> &group : groups) {
            for (const FileView &f : group)
                out() << QStringLiteral("%1: %2").arg(f.collection, f.path) << Qt::endl;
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
    if (command == QLatin1String("exportar") && args.size() >= 2) {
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
    if (command == QLatin1String("copias") && args.size() <= 2) {
        Backups backups(store.path());
        if (args.size() == 2 && args[1] == QLatin1String("hacer")) {
            const QString path = backups.make(store, QDateTime::currentDateTimeUtc(), &cancelRequested);
            if (path.isEmpty())
                return fail(QStringLiteral("No se ha hecho: se ha cancelado, o la está haciendo otro programa."));
            out() << path << Qt::endl;
            return 0;
        }
        if (args.size() == 1) {
            const QList<Backup> all = backups.list();
            for (const Backup &b : all)
                out() << QLocale().toString(b.when.toLocalTime(), QLocale::ShortFormat) << QStringLiteral("  ") << size(b.bytes)
                      << QStringLiteral("  ") << b.path << Qt::endl;
            out() << QStringLiteral("%1 copias").arg(all.size()) << Qt::endl;
            return 0;
        }
    }
    return fail(QString::fromUtf8(usage));
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("libros"));
    QCoreApplication::setApplicationVersion(QStringLiteral(LIBROS_VERSION));
#ifdef Q_OS_WIN
    SetConsoleOutputCP(CP_UTF8);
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
    if (args.isEmpty())
        return fail(QString::fromUtf8(usage));

    try {
        ReaderRegistry readers;
        formats::registerAllFormats(readers);
        // Con el catálogo cerrado, que es el que se va a cambiar.
        if (args.size() == 3 && args[0] == QLatin1String("copias") && args[1] == QLatin1String("recuperar")) {
            const QString aside = Backups(parser.value(QStringLiteral("catalogo"))).restore(args[2]);
            out() << QStringLiteral("Copia recuperada.") << Qt::endl;
            if (!aside.isEmpty())
                out() << QStringLiteral("El catálogo de antes está en %1").arg(aside) << Qt::endl;
            return 0;
        }
        const auto store = Store::open(parser.value(QStringLiteral("catalogo")));
        return runCommand(*store, readers, args, parser);
    } catch (const Error &e) {
        err() << e.message() << Qt::endl;
        if (!e.details().isEmpty() && qEnvironmentVariableIsSet("LIBROS_DETALLES"))
            err() << e.details() << Qt::endl;
        return 1;
    }
}
