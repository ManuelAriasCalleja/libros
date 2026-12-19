// Valores sueltos de los metadatos: ISBN, idioma y fecha, llevados a una forma única.
#pragma once

#include <QString>

namespace libros {

// ISBN de 13 cifras, con el dígito de control comprobado; los de 10 se convierten. Vacío
// si el texto no contiene un ISBN válido.
QString normalizeIsbn(const QString &text);

// Código de dos letras cuando lo hay («es-ES», «spa», «Español» → «es»). Vacío si no se
// sabe o es «und».
QString normalizeLanguage(const QString &text);

// «AAAA», «AAAA-MM» o «AAAA-MM-DD», según la precisión del original. Vacía si no es una
// fecha creíble (Calibre escribe 0101-01-01 cuando no la sabe).
QString normalizeDate(const QString &text);

// «2», «2.5», «1000001»: sin ceros de más, sin exponente y sin perder cifras.
QString plainNumber(double value);

} // namespace libros
