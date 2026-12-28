# Libros — cataloga colecciones de libros electrónicos sin modificar nunca los ficheros (solo quita los
# que mande el usuario: repetidos o con algún problema).
#
# Tres capas: `modules/core` (catálogo, escáner, búsqueda) no conoce ningún formato ni
# ninguna ventana; `modules/formats` lee los formatos y `modules/covers` saca las portadas;
# los clientes (`app`, la aplicación de escritorio, y `cli`) solo hablan con el núcleo.

cmake_minimum_required(VERSION 3.21)

project(Libros
        VERSION 0.3.0
        DESCRIPTION "Catálogo de colecciones de libros electrónicos en C++20 y Qt 6"
        LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LIBROS_BUILD_TESTS "Compilar las pruebas" ON)
option(LIBROS_ENABLE_SANITIZERS "Compilar con los detectores de errores de memoria y de comportamiento indefinido" OFF)
option(LIBROS_WARNINGS_AS_ERRORS "Tratar los avisos del compilador como errores" OFF)

include(cmake/LibrosCompileOptions.cmake)
include(cmake/LibrosZlib.cmake)

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Sql Widgets LinguistTools)
# Para señalar un libro en el gestor de archivos, en Linux.
find_package(Qt6 6.4 QUIET OPTIONAL_COMPONENTS DBus)
find_package(Threads REQUIRED)
qt_standard_project_setup()

if(LIBROS_BUILD_TESTS)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
    enable_testing()
endif()

add_subdirectory(modules/core)
add_subdirectory(modules/formats)
add_subdirectory(modules/covers)
add_subdirectory(cli)
add_subdirectory(app)

message(STATUS "Libros ${PROJECT_VERSION}")
message(STATUS "  Qt          : ${Qt6_VERSION}")
message(STATUS "  pruebas     : ${LIBROS_BUILD_TESTS}")
message(STATUS "  detectores  : ${LIBROS_ENABLE_SANITIZERS}")
