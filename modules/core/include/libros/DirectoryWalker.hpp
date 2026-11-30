// Recorrido de una colección (E-1). Distingue lo que no está de lo que no se ha podido
// mirar: una carpeta ilegible nunca debe hacer creer que sus libros se han borrado (E-9).
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

namespace libros {

struct WalkEntry {
    QString path; // relativa a la raíz, con «/»
    qint64 size = 0;
    qint64 mtimeMs = 0; // milisegundos desde 1970, UTC: igual en Windows y en Linux (NF-14)
};

struct WalkResult {
    bool rootAccessible = false;
    bool cancelled = false;
    QList<WalkEntry> files;
    QList<WalkEntry> sidecars; // ficheros de metadatos de otros programas
    QStringList unreadableDirs; // relativas a la raíz
    QStringList invalidNames;   // rutas, aproximadas, de lo que no se puede representar
    qint64 entriesSeen = 0;     // todo lo que hay, sean libros o no
};

enum class FileKind { Ignored, Book, Ambiguous, Sidecar };

// `kind` dice por el nombre qué es un fichero; `progress` recibe cuántos libros van. Los
// `Ambiguous` de la carpeta de un programa (la que tiene bibliotecas .dll) no se cuentan: son
// su ayuda, sus licencias o sus complementos.
WalkResult walkCollection(const QString &root, const std::function<FileKind(const QString &name)> &kind,
    const std::atomic<bool> *cancel = nullptr, const std::function<void(qint64 found)> &progress = {});

} // namespace libros
