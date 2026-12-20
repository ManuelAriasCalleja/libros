#include "Opener.hpp"

#ifdef Q_OS_WIN
#include "WindowsHandlers.hpp"
#else
#include "DesktopEntries.hpp"
#endif

#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QUrl>

#ifdef LIBROS_HAVE_DBUS
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#endif

namespace libros {

bool DesktopOpener::open(const QString &path, const QString &format, const QString &viewer)
{
#ifdef Q_OS_WIN
    const QList<Viewer> ranked = rankViewers(format, windowsViewers(format));
    const Viewer *chosen = chooseViewer(ranked, viewer);
    if (chosen && openWithWindowsViewer(*chosen, format, path))
        return true;
#else
    const DesktopEntries entries(DesktopEntries::systemPlaces());
    const QList<Viewer> ranked = rankViewers(format, entries.viewers(format));
    const Viewer *chosen = chooseViewer(ranked, viewer);
    if (const std::optional<Command> command = chosen ? entries.command(chosen->id, path) : std::nullopt) {
        QProcess process;
        process.setProgram(command->program);
        process.setArguments(command->arguments);
        process.setWorkingDirectory(QDir::homePath());
        // Lo que diga por la consola no es de este programa.
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
        if (process.startDetached())
            return true;
    }
#endif
    // Sin ninguno conocido, lo que diga el sistema.
    return QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

QMap<QString, QList<Viewer>> DesktopOpener::viewers(const QStringList &formats)
{
    QMap<QString, QList<Viewer>> result;
#ifdef Q_OS_WIN
    for (const QString &format : formats)
        result.insert(format, rankViewers(format, windowsViewers(format)));
#else
    const DesktopEntries entries(DesktopEntries::systemPlaces());
    for (const QString &format : formats)
        result.insert(format, rankViewers(format, entries.viewers(format)));
#endif
    return result;
}

bool DesktopOpener::showInFolder(const QString &path)
{
#ifdef Q_OS_WIN
    // Con las comillas donde las quiere el Explorador: puestas por Qt, una ruta con comas no la entiende.
    QProcess explorer;
    explorer.setProgram(QStringLiteral("explorer.exe"));
    explorer.setNativeArguments(QStringLiteral("/select,\"%1\"").arg(QDir::toNativeSeparators(path)));
    if (explorer.startDetached())
        return true;
#endif
#ifdef LIBROS_HAVE_DBUS
    // Nautilus, Nemo, Dolphin y Caja entienden este mensaje y dejan el fichero seleccionado.
    QDBusMessage message = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.FileManager1"),
        QStringLiteral("/org/freedesktop/FileManager1"), QStringLiteral("org.freedesktop.FileManager1"),
        QStringLiteral("ShowItems"));
    message << QStringList { QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded) } << QString();
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected() && bus.interface()
        && (bus.interface()->isServiceRegistered(QStringLiteral("org.freedesktop.FileManager1"))
            || bus.interface()->activatableServiceNames().value().contains(
                QStringLiteral("org.freedesktop.FileManager1")))
        && bus.send(message))
        return true;
#endif
    return QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
}

} // namespace libros
