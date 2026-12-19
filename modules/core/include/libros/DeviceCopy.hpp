// Copia libros del catálogo a un eReader. De las colecciones solo se lee; en el eReader solo se
// añade: nunca se borra ni se sustituye nada de lo que haya.
#pragma once

#include "libros/Devices.hpp"
#include "libros/FormatReader.hpp"
#include "libros/Store.hpp"

#include <atomic>
#include <functional>

namespace libros {

struct CopyProgress {
    int done = 0;
    int total = 0;
    qint64 bytes = 0;
    qint64 totalBytes = 0;
    QString title; // el que se está copiando
};

// Un libro que no se ha copiado, y por qué.
struct SkippedBook {
    enum class Reason {
        Format,      // el eReader no abre ninguno de los formatos en que está
        Unavailable, // su fichero no está, o no está accesible ahora
        ReadError,
        WriteError,
    };
    QString title;
    Reason reason = Reason::Format;
    QStringList formats; // en los que está
};

struct CopySummary {
    // Por qué no se ha llegado al final.
    enum class Stop { None, Cancelled, NoSpace, Disconnected, NotWritable, InsideCollection, Failed };
    Stop stop = Stop::None;
    int copied = 0;
    int already = 0; // ya estaban en el eReader
    QList<SkippedBook> skipped;
    qint64 neededBytes = 0; // con `NoSpace`
    qint64 freeBytes = 0;
    QString collection; // con `InsideCollection`
};

// De cada libro se copia un fichero: el del formato que mejor abra el eReader. Si no caben todos
// no se copia ninguno. Al cancelar, o si algo falla, no queda ningún fichero a medias.
CopySummary copyToDevice(Store &store, const ReaderRegistry &readers, const Device &device,
    const QList<qint64> &workIds, const VolumeLister &volumes, const std::atomic<bool> *cancel = nullptr,
    const std::function<void(const CopyProgress &)> &progress = {});

} // namespace libros
