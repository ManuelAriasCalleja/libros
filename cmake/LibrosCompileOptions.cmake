# Opciones de compilación comunes a todos los objetivos del proyecto.
#
# `libros_common` es un objetivo INTERFACE: no lleva código, solo las opciones que hereda
# cada módulo al enlazar con él.

add_library(libros_common INTERFACE)
add_library(Libros::common ALIAS libros_common)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(libros_common INTERFACE
        -Wall -Wextra -Wpedantic
        -Wshadow                # un nombre local que tapa a otro de fuera
        -Wnon-virtual-dtor      # borrar por la clase base sin destructor virtual
        -Wcast-align
        -Woverloaded-virtual    # una redefinición que oculta sin querer la de la base
    )
    if(LIBROS_WARNINGS_AS_ERRORS)
        target_compile_options(libros_common INTERFACE -Werror)
    endif()
elseif(MSVC)
    # /utf-8: los fuentes están en UTF-8 y llevan tildes y eñes en los textos; sin esta
    # opción, el compilador de Microsoft los lee en la página de códigos del sistema y
    # los textos salen estropeados en la ventana.
    # /permissive-: el C++ estándar, sin las licencias antiguas de Microsoft.
    target_compile_options(libros_common INTERFACE /W4 /utf-8 /permissive- /Zc:__cplusplus)
    if(LIBROS_WARNINGS_AS_ERRORS)
        target_compile_options(libros_common INTERFACE /WX)
    endif()
endif()

if(LIBROS_ENABLE_SANITIZERS)
    # ASan (address sanitizer) detecta errores de memoria: usar lo ya liberado, salirse de
    # un vector, fugas. UBSan (undefined behaviour sanitizer) detecta desbordamientos de
    # enteros con signo, conversiones indebidas y punteros nulos. Los dos hacen el programa
    # más lento, por eso no van por defecto.
    target_compile_options(libros_common INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer -g)
    target_link_options(libros_common INTERFACE
        -fsanitize=address,undefined)
endif()
