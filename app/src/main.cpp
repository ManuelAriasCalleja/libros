// libros — la aplicación de escritorio.

#include "Languages.hpp"
#include "MainWindow.hpp"
#include "Opener.hpp"
#include "Session.hpp"
#include "Settings.hpp"

#include "libros/formats/Formats.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QIcon>
#include <QLibraryInfo>
#include <QLocale>
#include <QTranslator>

#include <thread>

using namespace libros;

namespace {

// Los textos y la forma de escribir los números y las fechas.
class Translations {
public:
    void apply(const QString &code)
    {
        const QString system = QLocale::system().name();
        const InterfaceLanguage &language = interfaceLanguage(code, system);
        // En español, siempre el de España; en los demás, el del sistema si es de ese idioma.
        const bool own = language.code != QLatin1String("es") && system.section(QLatin1Char('_'), 0, 0) == language.code;
        QLocale::setDefault(own ? QLocale::system() : language.locale);
        QCoreApplication::removeTranslator(&own_);
        QCoreApplication::removeTranslator(&qt_);
        // En español también hace falta: los plurales («1 libro», «2 libros») salen de ahí.
        if (own_.load(QStringLiteral(":/i18n/libros_%1.qm").arg(language.code)))
            QCoreApplication::installTranslator(&own_);
        // En el instalador de Windows están junto al programa, y con otro nombre.
        const QString installed = QLibraryInfo::path(QLibraryInfo::TranslationsPath);
        const QString bundled = QCoreApplication::applicationDirPath() + QStringLiteral("/translations");
        // Las de Qt en portugués solo son las de Brasil, también para quien lo tiene de otro sitio.
        if (qt_.load(QLocale(), QStringLiteral("qtbase"), QStringLiteral("_"), installed)
            || qt_.load(language.locale, QStringLiteral("qtbase"), QStringLiteral("_"), installed)
            || qt_.load(QLocale(), QStringLiteral("qt"), QStringLiteral("_"), bundled)
            || qt_.load(language.locale, QStringLiteral("qt"), QStringLiteral("_"), bundled))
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
    // Con este nombre encuentra el escritorio de Linux el lanzador, y con él el icono.
    QApplication::setDesktopFileName(QStringLiteral("libros"));
    QIcon icon;
    for (const int size : { 16, 24, 32, 48, 64, 128, 256 })
        icon.addFile(QStringLiteral(":/icons/libros-%1.png").arg(size));
    QApplication::setWindowIcon(icon);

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

    DesktopOpener opener;
    const int code = runSession({ catalog, cache, readers, settings, opener, [&translations](MainWindow &window) {
                                     window.applyLanguage = [&translations](const QString &language) { translations.apply(language); };
                                 } });
    cleaner.join();
    return code;
}
