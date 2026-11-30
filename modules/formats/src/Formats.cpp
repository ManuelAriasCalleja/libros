#include "libros/formats/Formats.hpp"

#include "Readers.hpp"

namespace libros::formats {

void registerAllFormats(ReaderRegistry &registry)
{
    // El orden solo importa cuando la extensión no casa con la firma: gana el primero que
    // la reconozca.
    registry.add(makeEpubReader());
    registry.add(makePdfReader());
    registry.add(makeMobiReader());
    registry.add(makeAzw3Reader());
    registry.add(makeFb2Reader());
    registry.add(makeCbzReader());
}

} // namespace libros::formats
