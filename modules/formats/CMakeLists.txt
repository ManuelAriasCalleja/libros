# modules/formats — un lector por formato. El núcleo no los conoce: los clientes los
# registran con `registerAllFormats`.

add_library(libros_formats STATIC
    src/ArchiveReaders.cpp
    src/BasicReaders.cpp
    src/CalibreSource.cpp
    src/EpubReader.cpp
    src/Fb2Reader.cpp
    src/Formats.cpp
    src/MobiReader.cpp
    src/OpfParser.cpp
    src/PdfInfo.cpp
    src/OemText.cpp
    src/OemText.hpp
    src/RarIndex.cpp
    src/SafeXml.cpp
    src/SafeXml.hpp
    src/ZipArchive.cpp
)
add_library(Libros::formats ALIAS libros_formats)

target_include_directories(libros_formats PUBLIC include PRIVATE src)
target_link_libraries(libros_formats PUBLIC Libros::core PRIVATE Libros::zlib Qt6::Sql)

if(LIBROS_BUILD_TESTS)
    add_subdirectory(tests)
endif()
