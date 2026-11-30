qt_add_executable(tst_covers tst_covers.cpp)
target_link_libraries(tst_covers PRIVATE Libros::covers Libros::formats libros_test_support Qt6::Test)
add_test(NAME tst_covers COMMAND tst_covers -o ${CMAKE_BINARY_DIR}/informe-tst_covers.txt,txt -o -,txt)
set_tests_properties(tst_covers PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
