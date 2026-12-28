// La papelera del sistema. Junto con `Cleanup`, lo único que quita ficheros de una colección, y solo los
// que diga el usuario (E-6, E-8).
#pragma once

#include <QString>

#include <memory>
#include <optional>

namespace libros {

class Trash {
public:
    virtual ~Trash() = default;

    // ¿La hay donde está este fichero o esta carpeta? En Windows no la tienen ni las carpetas de red ni las
    // memorias USB, y el sistema borraría del todo sin decirlo.
    virtual bool isAvailable(const QString &path) = 0;
    // Dónde ha quedado, para poder devolverlo; vacío, si el sistema no lo dice. Nada, si no se ha podido.
    virtual std::optional<QString> move(const QString &path) = 0;
    // Lo devuelve a su sitio, si no hay ya otra cosa en él.
    virtual bool restore(const QString &trashed, const QString &path) = 0;
};

std::shared_ptr<Trash> systemTrash();

} // namespace libros
