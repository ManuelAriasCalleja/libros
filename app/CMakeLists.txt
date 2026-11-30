# app — la aplicación de escritorio. Todo lo que toca Qt Widgets vive aquí.
#
# Casi todo va en la biblioteca `libros_gui`, para que las pruebas enlacen con lo mismo que
# el programa; el ejecutable solo añade `main.cpp`.

include(GNUInstallDirs)

add_library(libros_gui STATIC
    src/AuthorsDialog.cpp
    src/AuthorsDialog.hpp
    src/BackupsDialog.cpp
    src/BackupsDialog.hpp
    src/BookModel.cpp
    src/BookModel.hpp
    src/BookPanel.cpp
    src/BookPanel.hpp
    src/CoverDelegate.cpp
    src/CoverDelegate.hpp
    src/CoverPainter.cpp
    src/CoverPainter.hpp
    src/DuplicatesDialog.cpp
    src/DuplicatesDialog.hpp
    src/EditDialog.cpp
    src/EditDialog.hpp
    src/FilterPanel.cpp
    src/FilterPanel.hpp
    src/IssuesDialog.cpp
    src/IssuesDialog.hpp
    src/LanguageNames.cpp
    src/LanguageNames.hpp
    src/MainWindow.cpp
    src/MainWindow.hpp
    src/Opener.cpp
    src/Opener.hpp
    src/PreferencesDialog.cpp
    src/PreferencesDialog.hpp
    src/ScanBar.cpp
    src/ScanBar.hpp
    src/Session.cpp
    src/Session.hpp
    src/Settings.cpp
    src/Settings.hpp
    src/VerticalScrollArea.hpp
)
target_include_directories(libros_gui PUBLIC src)
target_link_libraries(libros_gui PUBLIC Libros::core Libros::formats Libros::covers Qt6::Widgets)
if(Qt6DBus_FOUND AND UNIX AND NOT APPLE)
    target_link_libraries(libros_gui PRIVATE Qt6::DBus)
    target_compile_definitions(libros_gui PRIVATE LIBROS_HAVE_DBUS)
endif()

qt_add_executable(libros src/main.cpp)
target_link_libraries(libros PRIVATE libros_gui)
target_compile_definitions(libros PRIVATE LIBROS_VERSION="${PROJECT_VERSION}")
# Sin consola detrás de la ventana en Windows.
set_target_properties(libros PROPERTIES WIN32_EXECUTABLE TRUE)

# Los textos van en español en el código; el inglés, en libros_en.ts. En libros_es.ts solo
# están los plurales. Para ponerlos al día:
#   cmake --build build --target libros_lupdate
qt_add_translations(libros TS_FILES translations/libros_en.ts translations/libros_es.ts
    SOURCES
        src/AuthorsDialog.cpp src/BackupsDialog.cpp src/BookModel.cpp src/BookPanel.cpp src/CoverDelegate.cpp src/DuplicatesDialog.cpp
        src/EditDialog.cpp src/FilterPanel.cpp src/IssuesDialog.cpp
        src/LanguageNames.cpp src/MainWindow.cpp src/PreferencesDialog.cpp src/ScanBar.cpp src/Session.cpp src/main.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Backups.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Export.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/FormatReader.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Library.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Store.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/StoreDuplicates.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/StoreEdit.cpp
    RESOURCE_PREFIX /i18n)

install(TARGETS libros RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(LIBROS_BUILD_TESTS)
    add_subdirectory(tests)
endif()
