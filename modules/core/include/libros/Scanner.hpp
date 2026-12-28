// Escaneo incremental de una colección (sección 4 de las especificaciones). Solo abre los
// ficheros de los libros en modo lectura (E-11).
#pragma once

#include "libros/FormatReader.hpp"
#include "libros/Store.hpp"

#include <QString>

#include <atomic>
#include <functional>
#include <optional>

namespace libros {

struct ScanProgress {
    enum class Stage { Walking, Matching, Reading, Hashing };
    Stage stage = Stage::Walking;
    qint64 done = 0;
    qint64 total = 0; // 0 si todavía no se sabe
};

struct ScanSummary {
    bool available = true;  // false: la carpeta no está accesible y no se ha tocado nada (E-9)
    bool cancelled = false; // lo ya leído queda guardado y el siguiente escaneo sigue (E-7)
    bool busy = false;      // otro programa está escaneando, y no se ha tocado nada
    qint64 seen = 0;        // ficheros de libro encontrados
    qint64 added = 0;
    qint64 updated = 0;
    qint64 moved = 0;
    qint64 missing = 0; // han desaparecido en este escaneo
    qint64 unreadable = 0;
    qint64 hashed = 0; // huellas completas calculadas
    qint64 elapsedMs = 0;
    int finishedCleanup = 0; // ficheros de una limpieza que no llegó a apuntarse: hay algo nuevo en el historial
};

// Lo que le pasa ahora a un fichero de una colección, leyéndolo otra vez como al escanear; nada, si se lee bien.
std::optional<IssueType> currentIssue(const QString &root, const QString &path, const ReaderRegistry &readers);

class Scanner {
public:
    struct Options {
        int threads = 0;      // 0: los que convengan a este ordenador
        int batchSize = 200;  // ficheros por transacción
        // ¿Hay alguien esperando para escribir? Entre transacción y transacción se le deja pasar.
        std::function<bool()> othersWaiting = {};
    };

    Scanner(Store &store, const ReaderRegistry &readers, const Options &options);
    Scanner(Store &store, const ReaderRegistry &readers);

    // Bloquea hasta terminar: la interfaz lo llama desde un hilo propio, con un Store propio.
    // `cancel` se puede poner a true desde cualquier hilo; `progress` se llama desde este.
    ScanSummary scan(qint64 collectionId, const std::atomic<bool> *cancel = nullptr,
        const std::function<void(const ScanProgress &)> &progress = {});

private:
    class Run;
    Store &store_;
    const ReaderRegistry &readers_;
    Options options_;
};

} // namespace libros
