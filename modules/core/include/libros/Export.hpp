// Exportar libros del catálogo a CSV o a JSON (NF-10).
#pragma once

#include <QChar>
#include <QList>
#include <QString>

#include <atomic>
#include <optional>

namespace libros {

class Store;

enum class ExportFormat { Csv, Json };

// Escribe esos libros, en ese orden, y devuelve cuántos; nada si se ha cancelado. El fichero solo
// aparece, o cambia el que hubiera, cuando está entero. No se escribe dentro de una colección.
// `separator` es el de las columnas del CSV.
std::optional<int> exportBooks(Store &store, const QList<qint64> &workIds, const QString &path, ExportFormat format,
    QChar separator = QLatin1Char(';'), const std::atomic<bool> *cancel = nullptr);

} // namespace libros
