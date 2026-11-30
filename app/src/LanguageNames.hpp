#pragma once

#include <QString>

namespace libros {

// «es» → «Español». Los menos frecuentes, con el nombre que les da su propio idioma.
QString languageName(const QString &code);
// «epub» → «EPUB».
QString formatName(const QString &format);

} // namespace libros
