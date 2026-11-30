// Errores del núcleo. El mensaje es para el usuario (I-5): sin códigos ni términos técnicos.
// El detalle técnico va aparte, para el registro.
#pragma once

#include <QString>

#include <stdexcept>

namespace libros {

class Error : public std::runtime_error {
public:
    explicit Error(const QString &message, const QString &details = {});
    const QString &message() const { return message_; }
    const QString &details() const { return details_; }

private:
    QString message_;
    QString details_;
};

} // namespace libros
