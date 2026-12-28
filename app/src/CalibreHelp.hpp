// Cómo se instala Calibre, que hace falta para convertir, en cada sistema. Son instrucciones para quien no sabe
// de informática: el programa no instala nada.
#pragma once

#include <QString>
#include <QStringList>

namespace libros {

// Los Linux, por cómo se instalan en ellos los programas.
enum class InstallPlatform { Windows, Debian, Fedora, Suse, Arch, OtherLinux };

// El de este ordenador.
InstallPlatform installPlatform();
// Por lo que dice /etc/os-release.
InstallPlatform linuxPlatform(const QString &osRelease);

struct InstallHelp {
    QStringList steps;
    QString command; // para pegar en el terminal; vacía si no hace falta
    QString page; // de dónde se descarga; vacía si no hace falta
};
InstallHelp calibreHelp(InstallPlatform platform);

} // namespace libros
