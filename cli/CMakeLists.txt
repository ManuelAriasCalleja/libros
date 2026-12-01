# cli — herramienta de línea de órdenes, para pruebas y automatización.

add_executable(libros-cli src/main.cpp)
target_link_libraries(libros-cli PRIVATE Libros::core Libros::formats)
target_compile_definitions(libros-cli PRIVATE LIBROS_VERSION="${PROJECT_VERSION}")

if(LIBROS_BUILD_TESTS)
    add_subdirectory(tests)
endif()
