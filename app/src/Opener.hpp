// Abre un libro con uno de los programas que tenga el usuario (I-4), o lo señala en su carpeta. Es
// una interfaz para que las pruebas no abran nada.
#pragma once

#include "Viewers.hpp"

#include <QMap>
#include <QString>

namespace libros {

class Opener {
public:
    virtual ~Opener() = default;
    // Con `viewer`, el que ha elegido el usuario para ese formato; si está vacío o ya no está
    // instalado, con el más adecuado.
    virtual bool open(const QString &path, const QString &format, const QString &viewer) = 0;
    virtual bool showInFolder(const QString &path) = 0;
    // Los que abren cada formato, del más adecuado al menos.
    virtual QMap<QString, QList<Viewer>> viewers(const QStringList &formats) = 0;
};

class DesktopOpener : public Opener {
public:
    bool open(const QString &path, const QString &format, const QString &viewer) override;
    bool showInFolder(const QString &path) override;
    QMap<QString, QList<Viewer>> viewers(const QStringList &formats) override;
};

} // namespace libros
