qt_add_executable(tst_app tst_app.cpp)
target_link_libraries(tst_app PRIVATE libros_gui libros_test_support Qt6::Test)
target_compile_definitions(tst_app PRIVATE TRANSLATIONS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../translations"
    QM_DIR="${PROJECT_BINARY_DIR}/app" FAKE_CONVERT="$<TARGET_FILE:fake_convert>")
add_dependencies(tst_app libros fake_convert) # el primero, para que estén hechas las traducciones
add_test(NAME tst_app COMMAND tst_app -o ${CMAKE_BINARY_DIR}/informe-tst_app.txt,txt -o -,txt)
# Las pruebas no abren ventanas.
set_tests_properties(tst_app PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
