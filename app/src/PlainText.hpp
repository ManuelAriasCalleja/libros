// Los textos que vienen de los libros, y los que escribe quien usa el programa, no son ni HTML ni atajos.
#pragma once

#include <QString>

namespace libros {

// Para un globo: si empieza como HTML, Qt lo interpretaría, imágenes de fuera incluidas.
inline QString plainToolTip(const QString &text)
{
    return text.isEmpty() ? QString()
                          : QStringLiteral("<qt>%1</qt>").arg(text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br/>")));
}

// Para un botón o un menú, donde «&» señala la letra del atajo.
inline QString withoutMnemonic(const QString &text) { return QString(text).replace(QLatin1Char('&'), QStringLiteral("&&")); }

// Una palabra larguísima (una dirección, el nombre de un fichero) no se puede partir y ensancharía la
// ventana: se le dice por dónde.
inline QString breakable(const QString &text)
{
    constexpr int longest = 20;
    QString out;
    int length = 0;
    for (const QChar c : text) {
        length = c.isSpace() ? 0 : length + 1;
        if (length > longest && !c.isLowSurrogate()) {
            out += QChar(0x200B);
            length = 1;
        }
        out += c;
    }
    return out;
}

} // namespace libros
