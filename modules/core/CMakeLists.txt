# modules/core — catálogo, escáner, metadatos y búsqueda. Depende de Qt Core y Qt Sql (que
# trae SQLite); no conoce ningún formato de libro ni ninguna ventana.

add_library(libros_core STATIC
    src/AuthorNames.cpp
    src/Backups.cpp
    src/CatalogFile.cpp
    src/CatalogFile.hpp
    src/Cleanup.cpp
    src/Convert.cpp
    src/Converter.cpp
    src/DeviceCopy.cpp
    src/Devices.cpp
    src/DirectoryWalker.cpp
    src/Errors.cpp
    src/Export.cpp
    src/FileContents.cpp
    src/FileNames.cpp
    src/Folder.cpp
    src/Folder.hpp
    src/FormatReader.cpp
    src/Hash.cpp
    src/Inside.cpp
    src/Inside.hpp
    src/Library.cpp
    include/libros/Library.hpp
    src/Memory.cpp
    src/MetadataSource.cpp
    src/Migrations.cpp
    src/Resolve.cpp
    src/Scanner.cpp
    src/Search.cpp
    src/SearchCache.hpp
    src/SimilarAuthors.cpp
    src/Store.cpp
    src/StoreDuplicates.cpp
    src/StoreEdit.cpp
    src/StoreSearch.cpp
    src/Text.cpp
    src/Trash.cpp
    src/Values.cpp
)
add_library(Libros::core ALIAS libros_core)

target_include_directories(libros_core PUBLIC include)
target_link_libraries(libros_core PUBLIC Libros::common Qt6::Core Qt6::Sql Threads::Threads PRIVATE Libros::zlib)

if(LIBROS_BUILD_TESTS)
    add_subdirectory(tests)
endif()
