# Libros — cataloga colecciones de libros electrónicos sin modificar nunca los ficheros.
#
# Tres capas: `modules/core` (catálogo, escáner, búsqueda) no conoce ningún formato ni
# ninguna ventana; `modules/formats` lee los formatos; los clientes (`cli` y, en la fase 2,
# la aplicación de escritorio) solo hablan con el núcleo.

cmake_minimum_required(VERSION 3.21)

project(Libros
        VERSION 0.1.0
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

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Sql)
find_package(Threads REQUIRED)
qt_standard_project_setup()

if(LIBROS_BUILD_TESTS)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
    enable_testing()
endif()

add_subdirectory(modules/core)
add_subdirectory(modules/formats)
add_subdirectory(cli)

message(STATUS "Libros ${PROJECT_VERSION}")
message(STATUS "  Qt          : ${Qt6_VERSION}")
message(STATUS "  pruebas     : ${LIBROS_BUILD_TESTS}")
message(STATUS "  detectores  : ${LIBROS_ENABLE_SANITIZERS}")
