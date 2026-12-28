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
    src/CalibreHelp.cpp
    src/CalibreHelp.hpp
    src/CleanupDialog.cpp
    src/CleanupDialog.hpp
    src/ConvertDialog.cpp
    src/ConvertDialog.hpp
    src/CopyDialog.cpp
    src/CopyDialog.hpp
    src/CoverDelegate.cpp
    src/CoverDelegate.hpp
    src/CoverPainter.cpp
    src/CoverPainter.hpp
    src/DesktopEntries.cpp
    src/DesktopEntries.hpp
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
    src/Languages.cpp
    src/Languages.hpp
    src/MainWindow.cpp
    src/MainWindow.hpp
    src/Opener.cpp
    src/PlainText.hpp
    src/Opener.hpp
    src/PreferencesDialog.cpp
    src/PreferencesDialog.hpp
    src/RemovalDialog.cpp
    src/RemovalDialog.hpp
    src/ScanBar.cpp
    src/ScanBar.hpp
    src/SelectedRows.hpp
    src/Session.cpp
    src/Session.hpp
    src/Settings.cpp
    src/Settings.hpp
    src/VerticalScrollArea.hpp
    src/Viewers.cpp
    src/Viewers.hpp
    src/WheelZoom.cpp
    src/WheelZoom.hpp
)
target_include_directories(libros_gui PUBLIC src)
target_link_libraries(libros_gui PUBLIC Libros::core Libros::formats Libros::covers Qt6::Widgets)
if(Qt6DBus_FOUND AND UNIX AND NOT APPLE)
    target_link_libraries(libros_gui PRIVATE Qt6::DBus)
    target_compile_definitions(libros_gui PRIVATE LIBROS_HAVE_DBUS)
endif()
if(WIN32)
    target_sources(libros_gui PRIVATE src/WindowsHandlers.cpp src/WindowsHandlers.hpp)
    target_link_libraries(libros_gui PRIVATE ole32 shell32 shlwapi uuid)
endif()

# En la biblioteca y no en el ejecutable, para que también los tengan las pruebas.
set(LIBROS_ICON_SIZES 16 24 32 48 64 128 256)
set(icons icons/manuel-arias-calleja.jpg)
foreach(size IN LISTS LIBROS_ICON_SIZES)
    list(APPEND icons icons/libros-${size}.png)
endforeach()
qt_add_resources(libros_gui icons PREFIX / FILES ${icons})

qt_add_executable(libros src/main.cpp)
if(WIN32)
    # El icono y los datos del .exe que enseña el explorador.
    configure_file(libros.rc.in ${CMAKE_CURRENT_BINARY_DIR}/libros.rc @ONLY)
    target_sources(libros PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/libros.rc)
endif()
target_link_libraries(libros PRIVATE libros_gui)
target_compile_definitions(libros PRIVATE LIBROS_VERSION="${PROJECT_VERSION}")
# Sin consola detrás de la ventana en Windows.
set_target_properties(libros PROPERTIES WIN32_EXECUTABLE TRUE)

# Los textos van en español en el código; los demás idiomas, en su fichero. En libros_es.ts solo
# están los plurales. Para ponerlos al día:
#   cmake --build build --target libros_lupdate
qt_add_translations(libros TS_FILES translations/libros_en.ts translations/libros_es.ts
        translations/libros_de.ts translations/libros_fr.ts translations/libros_it.ts translations/libros_pt.ts
    SOURCES
        src/AuthorsDialog.cpp src/BackupsDialog.cpp src/BookModel.cpp src/BookPanel.cpp src/CalibreHelp.cpp src/CleanupDialog.cpp src/ConvertDialog.cpp src/CopyDialog.cpp
        src/CoverDelegate.cpp src/DuplicatesDialog.cpp
        src/EditDialog.cpp src/FilterPanel.cpp src/IssuesDialog.cpp
        src/LanguageNames.cpp src/MainWindow.cpp src/PreferencesDialog.cpp src/RemovalDialog.cpp src/ScanBar.cpp src/Session.cpp src/Viewers.cpp src/main.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Backups.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Cleanup.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Export.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/FormatReader.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Library.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/Store.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/StoreDuplicates.cpp
        ${PROJECT_SOURCE_DIR}/modules/core/src/StoreEdit.cpp
    RESOURCE_PREFIX /i18n)

install(TARGETS libros RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(UNIX AND NOT APPLE)
    install(FILES ${PROJECT_SOURCE_DIR}/packaging/linux/libros.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    foreach(size IN LISTS LIBROS_ICON_SIZES)
        install(FILES icons/libros-${size}.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps RENAME libros.png)
    endforeach()
    install(FILES icons/libros.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
endif()

if(LIBROS_BUILD_TESTS)
    add_subdirectory(tests)
endif()
