// Interfaz de lector de formato. El núcleo no conoce ningún formato concreto: cada uno es
// un módulo que implementa esta interfaz y se apunta en el registro.
#pragma once

#include "libros/Metadata.hpp"

#include <QByteArray>
#include <QIODevice>
#include <QString>
#include <QStringList>

#include <memory>
#include <optional>
#include <vector>

namespace libros {

struct ReadResult {
    BookMetadata metadata;
    std::optional<IssueType> issue;
    QString issueDetails;
    bool readable = true; // false: no se ha podido sacar nada del fichero
};

class FormatReader {
public:
    virtual ~FormatReader() = default;

    virtual QString format() const = 0;         // «epub»
    virtual QStringList extensions() const = 0; // en minúsculas y sin punto
    // Cambia cuando el lector aprende a leer algo más: los ficheros leídos con una versión
    // anterior se vuelven a leer en el siguiente escaneo.
    virtual int version() const = 0;
    // false: solo reconoce el formato, y los metadatos salen del nombre del fichero.
    virtual bool extractsMetadata() const = 0;
    // `head` son los primeros octetos del fichero.
    virtual bool matchesSignature(const QByteArray &head) const = 0;
    // `device` está abierto en solo lectura. Se llama desde varios hilos a la vez.
    virtual ReadResult read(QIODevice &device) const = 0;
};

class ReaderRegistry {
public:
    void add(std::unique_ptr<FormatReader> reader);

    bool knowsExtension(const QString &extension) const;
    // El lector de un fichero, por su extensión y por su firma (E-1). Si la firma no
    // corresponde a la extensión, se prueban los demás; nullptr si ninguno la reconoce.
    const FormatReader *find(const QString &extension, const QByteArray &head) const;
    const FormatReader *byExtension(const QString &extension) const;
    const FormatReader *byFormat(const QString &format) const;

private:
    std::vector<std::unique_ptr<FormatReader>> readers_;
};

// «Título.EPUB» → «epub»
QString extensionOf(const QString &fileName);

// Octetos que hacen falta para reconocer la firma de cualquier formato.
inline constexpr qint64 signatureSize = 1024;

} // namespace libros
