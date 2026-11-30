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
    QStringList unreadableDirs; // relativas a la raíz
    QStringList invalidNames;   // rutas, aproximadas, de lo que no se puede representar
    qint64 entriesSeen = 0;     // todo lo que hay, sean libros o no
};

// `accept` decide por el nombre si un fichero interesa; `progress` recibe cuántos van.
WalkResult walkCollection(const QString &root, const std::function<bool(const QString &name)> &accept,
    const std::atomic<bool> *cancel = nullptr, const std::function<void(qint64 found)> &progress = {});

} // namespace libros
