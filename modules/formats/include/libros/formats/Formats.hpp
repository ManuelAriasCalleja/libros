// Todos los formatos que el programa sabe leer (E-2).
#pragma once

#include "libros/FormatReader.hpp"

namespace libros::formats {

void registerAllFormats(ReaderRegistry &registry);

} // namespace libros::formats
