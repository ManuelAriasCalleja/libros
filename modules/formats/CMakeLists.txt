# modules/formats — un lector por formato. El núcleo no los conoce: los clientes los
# registran con `registerAllFormats`.

add_library(libros_formats STATIC
    src/BasicReaders.cpp
    src/EpubReader.cpp
    src/Formats.cpp
    src/OpfParser.cpp
    src/ZipArchive.cpp
)
add_library(Libros::formats ALIAS libros_formats)

target_include_directories(libros_formats PUBLIC include PRIVATE src)
target_link_libraries(libros_formats PUBLIC Libros::core PRIVATE Libros::zlib)

if(LIBROS_BUILD_TESTS)
    add_subdirectory(tests)
endif()
