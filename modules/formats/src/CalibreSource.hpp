// Las bibliotecas de Calibre: su base de datos (metadata.db) y los metadata.opf que deja en
// la carpeta de cada libro.
#pragma once

#include "libros/MetadataSource.hpp"

#include <memory>

namespace libros::formats {

std::unique_ptr<MetadataSource> makeCalibreSource();

} // namespace libros::formats
