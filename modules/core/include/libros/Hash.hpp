// Huellas de contenido (E-4). XXH64: rápida y no criptográfica; con 64 bits, la
// probabilidad de que dos libros distintos coincidan por azar en un catálogo de 100 000
// ficheros es del orden de una entre mil millones.
#pragma once

#include <QByteArray>
#include <QIODevice>
#include <QtGlobal>

#include <atomic>
#include <optional>

namespace libros {

quint64 xxh64(const void *data, size_t size, quint64 seed = 0);

// Tamaño del bloque inicial y del final que entran en la huella rápida.
inline constexpr qint64 quickHashBlock = 64 * 1024;

// Tamaño más los bloques inicial y final. Vacía si hay un error de lectura.
std::optional<quint64> quickHash(QIODevice &device);

// El contenido completo, a trozos. Vacía si hay un error de lectura o se cancela.
std::optional<quint64> fullHash(QIODevice &device, const std::atomic<bool> *cancel = nullptr);

} // namespace libros
