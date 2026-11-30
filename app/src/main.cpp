// libros — la aplicación de escritorio.

#include "MainWindow.hpp"
#include "Opener.hpp"
#include "Settings.hpp"

#include "libros/Backups.hpp"
#include "libros/Errors.hpp"
#include "libros/formats/Formats.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QLibraryInfo>
#include <QLocale>
#include <QTimer>
#include <QTranslator>

#include <thread>

using namespace libros;

namespace {

// Los textos del código están en español; el inglés, en un recurso. Quien tiene el sistema en
// otra lengua de España ve el programa en español; los demás, en inglés.
class Translations {
public:
    void apply(const QString &code)
    {
        static const QStringList spanish { QStringLiteral("es"), QStringLiteral("ca"), QStringLiteral("gl"),
            QStringLiteral("eu"), QStringLiteral("ast"), QStringLiteral("an") };
        const QString system = QLocale::system().name().section(QLatin1Char('_'), 0, 0);
        const bool inSpanish = code == QLatin1String("es") || (code.isEmpty() && spanish.contains(system));
        QLocale::setDefault(inSpanish
                ? QLocale(QLocale::Spanish, QLocale::Spain)
                : (system == QLatin1String("en") ? QLocale::system() : QLocale(QLocale::English)));
        QCoreApplication::removeTranslator(&own_);
        QCoreApplication::removeTranslator(&qt_);
        // En español también hace falta: los plurales («1 libro», «2 libros») salen de ahí.
        if (own_.load(inSpanish ? QStringLiteral(":/i18n/libros_es.qm") : QStringLiteral(":/i18n/libros_en.qm")))
            QCoreApplication::installTranslator(&own_);
        if (qt_.load(QLocale(), QStringLiteral("qtbase"), QStringLiteral("_"),
                QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
            QCoreApplication::installTranslator(&qt_);
    }

private:
    QTranslator own_;
    QTranslator qt_;
};

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    // Sin organización: la carpeta de datos es la misma que la de libros-cli.
    QApplication::setApplicationName(QStringLiteral("libros"));
    QApplication::setApplicationDisplayName(QStringLiteral("Libros"));
    QApplication::setApplicationVersion(QStringLiteral(LIBROS_VERSION));

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({ QStringLiteral("catalogo"), QStringLiteral("Fichero del catálogo."), QStringLiteral("ruta"),
        Store::defaultPath() });
    parser.addOption({ QStringLiteral("cache"), QStringLiteral("Carpeta de las portadas."), QStringLiteral("ruta"),
        covers::CoverLoader::defaultCacheFolder() });
    parser.addOption({ QStringLiteral("ajustes"), QStringLiteral("Fichero de ajustes."), QStringLiteral("ruta") });
    parser.process(app);

    Settings settings(parser.value(QStringLiteral("ajustes")));
    Translations translations;
    translations.apply(settings.language());

    auto readers = std::make_shared<ReaderRegistry>();
    formats::registerAllFormats(*readers);
    const QString cache = parser.value(QStringLiteral("cache"));
    const QString catalog = parser.value(QStringLiteral("catalogo"));

    // Que la caché de portadas no crezca sin fin.
    std::thread cleaner([cache] { covers::CoverLoader::trim(cache, qint64(500) * 1024 * 1024); });

    // Recuperar una copia de seguridad cierra la ventana y la biblioteca, cambia el catálogo y
    // vuelve a abrirlas.
    QString notice;
    int code = 0;
    for (;;) {
        QString backup;
        {
            covers::CoverLoader covers(cache, readers);
            Library library(catalog, readers);
            DesktopOpener opener;
            MainWindow window(library, covers, settings, opener);
            window.applyLanguage = [&translations](const QString &language) { translations.apply(language); };
            window.requestRestore = [&](const QString &path) {
                backup = path;
                window.close();
                QCoreApplication::exit(0);
            };
            window.show();
            window.start();
            if (!notice.isEmpty())
                QTimer::singleShot(0, &window, [&window, notice] { window.showError(notice); });
            code = QApplication::exec();
        }
        if (backup.isEmpty())
            break;
        try {
            Backups(catalog).restore(backup);
            notice = QCoreApplication::translate("main", "Se ha recuperado la copia de seguridad.");
        } catch (const Error &e) {
            notice = e.message();
        }
    }
    cleaner.join();
    return code;
}
