// Los nombres de dentro de los comprimidos: UTF-8, o la página de códigos de MS-DOS o de Windows de quien
// los hizo, que casi nunca lo dice.
#pragma once

#include <QByteArray>
#include <QString>

namespace libros::formats {

QString decodeOem(const QByteArray &raw);

} // namespace libros::formats
