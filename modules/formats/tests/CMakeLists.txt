# Las pruebas del escáner están aquí porque usan epubs de verdad, hechos al vuelo.
function(libros_formats_test name)
    qt_add_executable(${name} ${name}.cpp EpubBuilder.hpp EpubBuilder.cpp)
    target_include_directories(${name} PRIVATE ../src)
    target_link_libraries(${name} PRIVATE Libros::formats Libros::zlib Qt6::Sql Qt6::Test)
    add_test(NAME ${name} COMMAND ${name} -o -,txt)
endfunction()

libros_formats_test(tst_epub)
libros_formats_test(tst_scanner)
libros_formats_test(tst_calibre)
