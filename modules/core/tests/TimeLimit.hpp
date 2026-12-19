// Los límites de tiempo de las pruebas son para ver que algo no se dispara, no para medir el ordenador: con
// MSVC en depuración, o con los detectores de errores, todo va muchas veces más despacio.
#pragma once

#include <QElapsedTimer>
#include <QRegularExpression>
#include <QString>
#include <QXmlStreamReader>

#include <algorithm>

namespace libros::test {

// `ms` en un ordenador corriente, pasado a este.
inline qint64 allowed(qint64 ms)
{
    static const double factor = [] {
        QElapsedTimer timer;
        timer.start();
        const QString text = QStringLiteral("<a>") + QStringLiteral("<b>Título largo &amp; más</b>").repeated(40000) + QStringLiteral("</a>");
        QXmlStreamReader xml(text);
        QString all;
        while (!xml.atEnd()) {
            xml.readNext();
            all += xml.text();
        }
        all.remove(QRegularExpression(QStringLiteral("[aeiou]")));
        return std::clamp(double(timer.elapsed()) / 40, 1.0, 25.0);
    }();
    return qint64(double(ms) * factor);
}

} // namespace libros::test
