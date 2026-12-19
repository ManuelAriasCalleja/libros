// Metadatos que no están dentro del libro sino al lado, puestos por otro programa (Calibre).
// Igual que con los formatos, el núcleo no conoce ninguno en concreto: cada fuente es un
// módulo que implementa esta interfaz y se apunta en el registro.
#pragma once

#include "libros/DirectoryWalker.hpp"
#include "libros/Metadata.hpp"

#include <QString>
#include <QStringList>

#include <memory>
#include <optional>

namespace libros {

// Lo que sabe una fuente sobre una colección, durante un escaneo. Se consulta desde varios
// hilos a la vez.
class ExternalMetadata {
public:
    virtual ~ExternalMetadata() = default;

    // Cambia cuando cambia lo que la fuente dice de ese libro; 0 si no dice nada. Tiene que
    // ser barato: se pide para todos los libros en cada escaneo.
    virtual quint64 signature(const QString &bookPath) const = 0;
    // `failed`: la fuente dice algo del libro, pero ahora no se puede leer. No es que no diga nada.
    virtual std::optional<BookMetadata> metadata(const QString &bookPath, bool &failed) const = 0;
    // No se ha podido mirar qué dice de este libro: vale lo que se supiera.
    virtual bool unknown(const QString &) const { return false; }
    // Ficheros de la fuente que no se han podido leer.
    virtual QStringList unreadable() const = 0;
};

class MetadataSource {
public:
    virtual ~MetadataSource() = default;

    virtual QString id() const = 0; // «calibre»
    virtual bool isSidecar(const QString &fileName) const = 0;
    // Nombre del fichero con la portada, en la carpeta del libro; vacío si la fuente no la pone.
    virtual QString coverFileName() const { return {}; }
    virtual std::unique_ptr<ExternalMetadata> open(const QString &root, const WalkResult &walk) const = 0;
};

// Lo que dice la fuente externa manda sobre lo que trae el fichero, campo a campo: es lo que
// alguien ha revisado. Lo que la fuente no sabe se toma del fichero.
BookMetadata mergeMetadata(const BookMetadata &file, const BookMetadata &external);

} // namespace libros
