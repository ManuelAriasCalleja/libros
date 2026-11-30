// El título y el autor que dice un PDF, sin interpretar nada más de él.
#pragma once

#include <QIODevice>
#include <QString>

namespace libros::formats {

struct PdfInfo {
    QString title;
    QString author;
    bool encrypted = false; // lo que diga está cifrado, y no se lee
};

// Nunca lanza: de un PDF estropeado, o del que no se entienda, no se saca nada.
PdfInfo readPdfInfo(QIODevice &device);

} // namespace libros::formats
