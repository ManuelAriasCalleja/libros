# modules/covers — portadas en miniatura (M-7). Es aparte del núcleo porque necesita Qt Gui
# para decodificar imágenes; sigue sin conocer ninguna ventana.

add_library(libros_covers STATIC
    src/CoverLoader.cpp
    include/libros/covers/CoverLoader.hpp
)
add_library(Libros::covers ALIAS libros_covers)

target_include_directories(libros_covers PUBLIC include)
target_link_libraries(libros_covers PUBLIC Libros::core Qt6::Gui)

if(LIBROS_BUILD_TESTS)
    add_subdirectory(tests)
endif()
