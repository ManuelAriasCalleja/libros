// Los nombres de los ficheros de un rar (versiones 4 y 5), sin descomprimir nada.
#pragma once

#include <QIODevice>
#include <QStringList>

namespace libros::formats {

struct RarIndex {
    QStringList names;
    bool complete = false;  // se ha llegado al final sin encontrar nada raro
    bool encrypted = false; // hasta los nombres están cifrados
    bool passwords = false; // se ven los nombres, pero hay ficheros con contraseña
};

RarIndex readRarIndex(QIODevice &device, int maximum);

} // namespace libros::formats
