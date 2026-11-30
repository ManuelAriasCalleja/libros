# zlib: la del sistema si está (Linux); si no (Windows), se descarga y se compila con el
# programa, para que el usuario no tenga que instalar nada (NF-15).

find_package(ZLIB QUIET)
if(ZLIB_FOUND)
    add_library(libros_zlib INTERFACE)
    target_link_libraries(libros_zlib INTERFACE ZLIB::ZLIB)
    message(STATUS "zlib del sistema: ${ZLIB_VERSION_STRING}")
else()
    include(FetchContent)
    enable_language(C)
    FetchContent_Declare(zlib
        URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
        URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23)
    set(ZLIB_BUILD_EXAMPLES OFF CACHE INTERNAL "")
    FetchContent_MakeAvailable(zlib)
    add_library(libros_zlib INTERFACE)
    target_link_libraries(libros_zlib INTERFACE zlibstatic)
    target_include_directories(libros_zlib SYSTEM INTERFACE
        ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
    message(STATUS "zlib descargada: 1.3.1")
endif()
add_library(Libros::zlib ALIAS libros_zlib)
