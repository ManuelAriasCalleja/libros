// El esquema del catálogo, como una lista de pasos numerados. Un paso publicado no se toca:
// todo cambio va en un paso nuevo al final. Véase docs/diseno/esquema.md.
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace libros {

struct Migration {
    int version;
    QString description;
    QStringList statements;
};

const QList<Migration> &builtInMigrations();

// Marca, en la cabecera del fichero SQLite, que es un catálogo de Libros («LIBR»).
inline constexpr int catalogApplicationId = 0x4C494252;

} // namespace libros
