// Una sesión del programa: la biblioteca y su ventana, de principio a fin.
#pragma once

#include "libros/FormatReader.hpp"

#include <QString>

#include <functional>
#include <memory>

namespace libros {

class MainWindow;
class Opener;
class Settings;

struct Session {
    QString catalog;
    QString cache;
    std::shared_ptr<const ReaderRegistry> readers;
    Settings &settings;
    Opener &opener;
    // Con cada ventana, antes de enseñarla.
    std::function<void(MainWindow &)> prepare;
};

// Abre la ventana y espera a que se cierre. Recuperar una copia de seguridad cierra la ventana y
// la biblioteca, cambia el catálogo y vuelve a abrirlas.
int runSession(const Session &session);

} // namespace libros
