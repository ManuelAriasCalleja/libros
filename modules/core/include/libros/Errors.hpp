// Errores del núcleo. El mensaje es para el usuario (I-5): sin códigos ni términos técnicos.
// El detalle técnico va aparte, para el registro.
#pragma once

#include <QString>

#include <stdexcept>

namespace libros {

class Error : public std::runtime_error {
public:
    // Qué se puede hacer: esperar, recuperar una copia del catálogo, actualizar el programa.
    enum class Kind { Other, Busy, Damaged, Newer };

    explicit Error(const QString &message, const QString &details = {}, Kind kind = Kind::Other);
    const QString &message() const { return message_; }
    const QString &details() const { return details_; }
    Kind kind() const { return kind_; }

private:
    QString message_;
    QString details_;
    Kind kind_;
};

} // namespace libros
