// Lo que hace falta al copiar o quitar ficheros para fiarse de lo que hay en el disco.
#pragma once

#include <QFileDevice>
#include <QString>

#include <atomic>

namespace libros {

// Enteros, y no por la huella. Falso también si alguno no se puede leer, o si se cancela.
bool haveSameContents(const QString &a, const QString &b, const std::atomic<bool> *cancel = nullptr);

// Espera a que lo escrito esté en el disco de verdad. Falso si ha fallado al guardarlo: que el sistema haya admitido
// los datos no quiere decir que hayan llegado.
bool syncToDisk(QFileDevice &file);

} // namespace libros
