// Lectura de zip, en solo lectura y desconfiando de todo: los ficheros vienen de cualquier
// parte y pueden estar truncados o hechos a propósito para agotar la memoria.
#pragma once

#include <QByteArray>
#include <QHash>
#include <QIODevice>
#include <QString>
#include <QStringList>

#include <stdexcept>
#include <vector>

namespace libros::formats {

class ZipError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ZipEntry {
    QString name;
    quint64 compressedSize = 0;
    quint64 size = 0;
    quint64 headerOffset = 0;
    quint32 crc = 0;
    quint16 method = 0;
    bool encrypted = false;
};

class ZipArchive {
public:
    // Lee el índice. Lanza ZipError si no es un zip o está truncado.
    explicit ZipArchive(QIODevice &device);

    const std::vector<ZipEntry> &entries() const { return entries_; }
    // Busca por nombre exacto y, si no está, sin distinguir mayúsculas. nullptr si no está.
    const ZipEntry *find(const QString &name) const;
    QByteArray read(const ZipEntry &entry, quint64 maximum) const;

private:
    QByteArray readAt(quint64 offset, quint64 size) const;
    void readDirectory(const QByteArray &end, qsizetype pos, quint64 endOffset, quint64 total);

    QIODevice &device_;
    std::vector<ZipEntry> entries_;
    QHash<QString, size_t> byName_;
    QHash<QString, size_t> byLowerName_;
};

} // namespace libros::formats
