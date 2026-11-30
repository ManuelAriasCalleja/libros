#include "Opener.hpp"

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

bool DesktopOpener::open(const QString &path) { return QDesktopServices::openUrl(QUrl::fromLocalFile(path)); }

bool DesktopOpener::showInFolder(const QString &path)
{
#ifdef Q_OS_WIN
    if (QProcess::startDetached(
            QStringLiteral("explorer.exe"), { QStringLiteral("/select,"), QDir::toNativeSeparators(path) }))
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
