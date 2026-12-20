// Qué hay en una carpeta, y si algo existe, preguntándoselo al sistema.
//
// En Windows no se hace con std::filesystem: con MinGW pasa por la biblioteca de C del sistema, y en
// muchos Windows esa dice que no existe nada cuya ruta empiece por «\\?\», que es como van todas.
#pragma once

#include <QString>

#include <functional>
#include <vector>

namespace libros {

enum class EntryType {
    File,
    Folder,
    Link,       // a lo que sea; en Windows, a un fichero
    FolderLink, // solo en Windows, que los distingue: no se siguen
    Other,
    Vanished,   // estaba en la lista y ya no está
    Unknown,    // está, pero no se ha podido saber qué es
};

struct FolderEntry {
    QString name;
    EntryType type = EntryType::Other;
    bool valid = true; // el nombre se puede representar y volver de él al original
};

struct FolderListing {
    bool opened = false;
    bool complete = false; // se ha llegado al final sin errores
    qint64 seen = 0;       // todo lo que hay, también lo que no interesa
    std::vector<FolderEntry> entries;
};

// `wanted` dice por el nombre lo que interesa; de lo demás no se mira nada.
FolderListing listFolder(const QString &folder, const std::function<bool(const QString &name)> &wanted);

enum class Presence {
    Present,
    Missing,   // el sistema asegura que no está
    Forbidden, // está, o eso parece, pero no deja mirar
    Unknown,   // no se sabe: la red, el disco
};

// Si es un enlace, lo que importa es si está aquello a lo que lleva.
Presence presenceOf(const QString &path);

} // namespace libros
