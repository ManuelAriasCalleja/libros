#include "CalibreHelp.hpp"

#include <QCoreApplication>
#include <QFile>

namespace libros {

InstallPlatform linuxPlatform(const QString &osRelease)
{
    QString id;
    QStringList names;
    const QStringList lines = osRelease.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString key = line.section(QLatin1Char('='), 0, 0).trimmed();
        QString value = line.section(QLatin1Char('='), 1).trimmed().toLower();
        value.remove(QLatin1Char('"')).remove(QLatin1Char('\''));
        if (key == QLatin1String("ID"))
            id = value;
        else if (key == QLatin1String("ID_LIKE"))
            names = value.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    }
    names.prepend(id);
    // Los de empresa se parecen a Fedora, pero no tienen Calibre.
    if (names.contains(QLatin1String("rhel")))
        return InstallPlatform::OtherLinux;
    for (const QString &name : std::as_const(names)) {
        if (name == QLatin1String("debian") || name == QLatin1String("ubuntu"))
            return InstallPlatform::Debian;
        if (name == QLatin1String("fedora"))
            return InstallPlatform::Fedora;
        if (name == QLatin1String("suse") || name.startsWith(QLatin1String("opensuse")))
            return InstallPlatform::Suse;
        if (name == QLatin1String("arch"))
            return InstallPlatform::Arch;
    }
    return InstallPlatform::OtherLinux;
}

InstallPlatform installPlatform()
{
#ifdef Q_OS_WIN
    return InstallPlatform::Windows;
#else
    for (const char *path : { "/etc/os-release", "/usr/lib/os-release" }) {
        QFile file(QString::fromLatin1(path));
        if (file.open(QIODevice::ReadOnly))
            return linuxPlatform(QString::fromUtf8(file.read(64 * 1024)));
    }
    return InstallPlatform::OtherLinux;
#endif
}

InstallHelp calibreHelp(InstallPlatform platform)
{
    InstallHelp help;
    const QString store = QCoreApplication::translate("CalibreHelp",
        "Abre la tienda de programas de tu ordenador, que puede llamarse «Software», «Centro de "
        "aplicaciones», «Gestor de software» o «Discover». Busca «calibre» e instálalo.");
    const QString back = QCoreApplication::translate(
        "CalibreHelp", "Cuando acabe, vuelve aquí y pulsa «Ya está instalado». No hace falta que abras Calibre.");
    switch (platform) {
    case InstallPlatform::Windows:
        help.page = QStringLiteral("https://calibre-ebook.com/download_windows");
        help.steps
            << QCoreApplication::translate(
                   "CalibreHelp", "Pulsa «Ir a la página de Calibre». Se abrirá en tu navegador, en inglés.")
            << QCoreApplication::translate(
                   "CalibreHelp", "Pulsa en ella «Download calibre» y espera a que se descargue.")
            << QCoreApplication::translate("CalibreHelp",
                   "Abre el fichero descargado y acepta lo que te vaya preguntando. Si Windows pide permiso para "
                   "instalarlo, di que sí.")
            << back;
        return help;
    case InstallPlatform::Debian:
        help.command = QStringLiteral("sudo apt install calibre");
        break;
    case InstallPlatform::Fedora:
        help.command = QStringLiteral("sudo dnf install calibre");
        break;
    case InstallPlatform::Suse:
        help.command = QStringLiteral("sudo zypper install calibre");
        break;
    case InstallPlatform::Arch:
        help.command = QStringLiteral("sudo pacman -S calibre");
        break;
    case InstallPlatform::OtherLinux:
        help.page = QStringLiteral("https://calibre-ebook.com/download_linux");
        help.steps
            << store
            << QCoreApplication::translate("CalibreHelp",
                   "Si ahí no está, pulsa «Ir a la página de Calibre». Está en inglés: copia la orden que hay en "
                   "«Binary install», pégala en el programa «Terminal» y pulsa Intro.")
            << back;
        return help;
    }
    help.steps << store
               << QCoreApplication::translate("CalibreHelp",
                      "Si ahí no está, abre el programa «Terminal», pega la orden de abajo y pulsa Intro. Te pedirá tu "
                      "contraseña: mientras la escribes no se ve nada, y es normal.")
               << back;
    return help;
}

} // namespace libros
