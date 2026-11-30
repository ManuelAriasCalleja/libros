// Abre un libro con el programa que el usuario tenga (I-4), o lo señala en su carpeta. Es una
// interfaz para que las pruebas no abran nada.
#pragma once

#include <QString>

namespace libros {

class Opener {
public:
    virtual ~Opener() = default;
    virtual bool open(const QString &path) = 0;
    virtual bool showInFolder(const QString &path) = 0;
};

class DesktopOpener : public Opener {
public:
    bool open(const QString &path) override;
    bool showInFolder(const QString &path) override;
};

} // namespace libros
