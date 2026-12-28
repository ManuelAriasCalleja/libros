// Convierte libros del catálogo a EPUB con Calibre. De las colecciones solo se lee, y ni siquiera lo hace
// Calibre: se le da una copia. El resultado va a una carpeta propia, donde diga el usuario, que es también una
// colección para que salga en el catálogo (`Collection::converted`). Es la única excepción a que en las
// colecciones no se guarda nada (E-11), y ahí solo se añade: no se borra ni se sustituye nada.
#pragma once

#include "libros/Converter.hpp"
#include "libros/FormatReader.hpp"
#include "libros/Store.hpp"

#include <atomic>
#include <functional>

namespace libros {

struct ConversionProgress {
    int done = 0;
    int total = 0;
    int percent = 0; // del que se está convirtiendo
    QString title;
};

// Un libro que no se ha convertido, y por qué.
struct UnconvertedBook {
    enum class Reason {
        Format, // Calibre no lee ninguno de los formatos en que está
        Protected, // contra copia: no se convierte, ni se intenta quitar la protección
        Unavailable, // su fichero no está, o no está accesible ahora
        ReadError,
        Failed, // Calibre no ha podido
    };
    QString title;
    Reason reason = Reason::Failed;
    QStringList formats; // en los que está
};

struct ConversionSummary {
    // Por qué no se ha llegado al final.
    enum class Stop { None, Cancelled, NoConverter, NoSpace, NotWritable, InsideCollection, Failed };
    Stop stop = Stop::None;
    int converted = 0;
    int already = 0; // el suyo ya estaba en la carpeta
    int alreadyEpub = 0; // no hacía falta: el libro está en EPUB
    QList<UnconvertedBook> skipped;
    QString collection; // con `InsideCollection`, de cuál es parte; si no, en la que salen los convertidos
    QString folder; // donde están, si se ha convertido alguno o ya lo estaba
    QString file; // uno de los convertidos, o de los que ya estaban, para enseñar dónde
    // Los que se pueden juntar con su original (`Library::joinCopies`), en cuanto se escanee la carpeta.
    QList<ConvertedCopy> copies;
};

// Los que Calibre sabe leer, del que mejor se convierte al que peor.
QStringList convertibleFormats();

// Dónde se guardan.
struct ConversionPlace {
    QString folder; // puede no existir todavía; vacía si en ninguna de las que se dicen se puede
    QString collection; // entonces, la colección de la que es parte la primera, si es por eso
};

// En la primera de `candidates` que valga. Si es la de los convertidos, en ella; si no, en una que se llama
// `name` dentro de ella, para que no entre en el catálogo lo demás que haya.
ConversionPlace conversionPlace(Store &store, const QStringList &candidates, const QString &name);

// `folder` es la que ha dado `conversionPlace`. De cada libro se convierte un fichero. Al cancelar, o si algo falla, no
// queda ninguno a medias. `waitingWrites` se sube mientras espera para apuntar algo en el catálogo, para que el
// escaneo que haya en marcha le deje sitio.
ConversionSummary convertToEpub(Store &store, const ReaderRegistry &readers, const ConverterFinder &find,
    const QString &folder, const QList<qint64> &workIds, const std::atomic<bool> *cancel = nullptr,
    const std::function<void(const ConversionProgress &)> &progress = {}, std::atomic<int> *waitingWrites = nullptr);

} // namespace libros
