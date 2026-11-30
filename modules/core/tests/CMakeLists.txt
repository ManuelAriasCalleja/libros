function(libros_core_test name)
    qt_add_executable(${name} ${name}.cpp)
    target_link_libraries(${name} PRIVATE Libros::core Qt6::Test)
    add_test(NAME ${name} COMMAND ${name} -o ${CMAKE_BINARY_DIR}/informe-${name}.txt,txt -o -,txt)
endfunction()

libros_core_test(tst_text)
libros_core_test(tst_store)
libros_core_test(tst_edit)
