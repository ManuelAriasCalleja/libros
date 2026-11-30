// El fichero OPF de un epub: los metadatos y la lista de piezas. Epub 2 y 3 (M-1).
#pragma once

#include "libros/Metadata.hpp"

#include <QByteArray>
#include <QString>

namespace libros::formats {

struct OpfDocument {
    BookMetadata metadata; // coverPath es relativo al OPF
    bool complete = false; // se ha leído hasta el final; si no, `error` dice por qué
    QString error;
};

OpfDocument parseOpf(const QByteArray &data);

// La ruta del OPF según META-INF/container.xml. Vacía si no la dice.
QString opfPathFromContainer(const QByteArray &data);

} // namespace libros::formats
