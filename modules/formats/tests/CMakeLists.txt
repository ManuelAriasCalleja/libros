# Los epub de las pruebas, hechos al vuelo. Los usan también las de otros módulos.
add_library(libros_test_support STATIC EpubBuilder.cpp EpubBuilder.hpp SignalRecorder.hpp)
target_include_directories(libros_test_support PUBLIC .)
target_link_libraries(libros_test_support PUBLIC Libros::common Qt6::Core PRIVATE Libros::zlib)

# Las pruebas del escáner y de la biblioteca están aquí porque usan epubs de verdad.
function(libros_formats_test name)
    qt_add_executable(${name} ${name}.cpp)
    target_include_directories(${name} PRIVATE ../src)
    target_link_libraries(${name} PRIVATE Libros::formats Libros::zlib libros_test_support Qt6::Sql Qt6::Test)
    add_test(NAME ${name} COMMAND ${name} -o ${CMAKE_BINARY_DIR}/informe-${name}.txt,txt -o -,txt)
endfunction()

libros_formats_test(tst_epub)
libros_formats_test(tst_scanner)
libros_formats_test(tst_calibre)
libros_formats_test(tst_library)
libros_formats_test(tst_copy)
libros_formats_test(tst_formats)
libros_formats_test(tst_export)

# El Calibre de mentira de las pruebas; las de la ventana también lo usan.
qt_add_executable(fake_convert fake_convert.cpp)
target_link_libraries(fake_convert PRIVATE libros_test_support Qt6::Core)
libros_formats_test(tst_convert)
target_compile_definitions(tst_convert PRIVATE FAKE_CONVERT="$<TARGET_FILE:fake_convert>")
add_dependencies(tst_convert fake_convert)
