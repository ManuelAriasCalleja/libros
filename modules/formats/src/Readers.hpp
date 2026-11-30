// Los lectores de cada formato. Es una cabecera interna: fuera del módulo solo se usa
// `registerAllFormats`.
#pragma once

#include "libros/FormatReader.hpp"

#include <memory>

#include <QString>

namespace libros::formats {

std::unique_ptr<FormatReader> makeEpubReader();
// Reconocen el formato por su firma; los metadatos salen del nombre del fichero.
std::unique_ptr<FormatReader> makePdfReader();
std::unique_ptr<FormatReader> makeMobiReader();
std::unique_ptr<FormatReader> makeAzw3Reader();
std::unique_ptr<FormatReader> makeFb2Reader();
std::unique_ptr<FormatReader> makeCbzReader();
// Documentos y otros formatos que se catalogan por el nombre: doc, rtf, txt, html, lit...
void registerDocuments(ReaderRegistry &registry);
// zip, rar, 7z y ace: cada uno es un libro, y los nombres de lo que llevan dentro se pueden
// buscar.
void registerArchives(ReaderRegistry &registry);

// ¿Es un fichero que se lee, por su extensión? Para elegir qué nombres de un comprimido
// merece la pena guardar.
bool isDocumentName(const QString &name);

} // namespace libros::formats
