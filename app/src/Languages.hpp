// Los idiomas de la ventana. Los textos del código están en español; los demás, en un recurso.
#pragma once

#include <QList>
#include <QLocale>
#include <QString>

namespace libros {

struct InterfaceLanguage {
    QString code; // el de su fichero, «libros_fr»
    QString name; // en ese mismo idioma
    QLocale locale; // el que se usa si el sistema está en otro
};

const QList<InterfaceLanguage> &interfaceLanguages();

// El elegido o, si no hay ninguno, el del sistema. Quien lo tiene en otra lengua de España ve el programa en
// español; aquellos para los que no hay traducción, en inglés. `system` es como «fr_CA».
const InterfaceLanguage &interfaceLanguage(const QString &chosen, const QString &system);

} // namespace libros
