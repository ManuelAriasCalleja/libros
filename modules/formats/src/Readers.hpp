// Los lectores de cada formato. Es una cabecera interna: fuera del módulo solo se usa
// `registerAllFormats`.
#pragma once

#include "libros/FormatReader.hpp"

#include <memory>

namespace libros::formats {

std::unique_ptr<FormatReader> makeEpubReader();
// Reconocen el formato por su firma; los metadatos salen del nombre del fichero.
std::unique_ptr<FormatReader> makePdfReader();
std::unique_ptr<FormatReader> makeMobiReader();
std::unique_ptr<FormatReader> makeAzw3Reader();
std::unique_ptr<FormatReader> makeFb2Reader();
std::unique_ptr<FormatReader> makeCbzReader();

} // namespace libros::formats
