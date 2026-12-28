// Lo que un lector de formato saca de un fichero, sin corregir ni completar.
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace libros {

enum class Role { Author, Translator, Illustrator };

struct Contributor {
    QString name;
    QString fileAs; // nombre para ordenar, si el fichero lo trae
    Role role = Role::Author;
};

struct BookMetadata {
    QString title;
    QList<Contributor> contributors;
    QString series;
    std::optional<double> seriesIndex;
    QString language;
    QString isbn;
    QString publisher;
    QString date;
    QString description;
    QStringList tags;
    QStringList contents; // nombres de lo que lleva dentro, si es un comprimido
    std::optional<int> rating; // de 0 a 10
    // Lo que dice es un indicio que no se puede dar por bueno solo (los PDF): vale si concuerda con
    // el nombre del fichero.
    bool weak = false;
    QString coverPath; // dónde está la portada dentro del fichero; vacío si no tiene

    bool hasAuthor() const
    {
        for (const Contributor &c : contributors) {
            if (c.role == Role::Author)
                return true;
        }
        return false;
    }
};

// Por qué un fichero, o una carpeta, no se ha podido leer bien (E-8).
enum class IssueType {
    Empty,          // el fichero no tiene nada
    Corrupt,        // no se puede interpretar
    Protected,      // lleva protección (DRM)
    WrongFormat,    // el contenido no es lo que dice la extensión
    NoPermission,   // no se puede abrir
    ReadError,      // se abre, pero falla la lectura
    UnreadableDir,  // una carpeta que no se puede recorrer
    InvalidName,    // un nombre que no se puede representar
    NameClash,      // dos ficheros que solo se distinguen por las mayúsculas o la forma Unicode
};

// Nombre con el que se guarda en el catálogo, y al revés.
QString issueCode(IssueType type);
std::optional<IssueType> issueFromCode(const QString &code);
// Explicación para el usuario.
QString issueText(IssueType type);
// ¿Merece la pena volver a intentarlo en el siguiente escaneo aunque el fichero no cambie?
bool isTransient(IssueType type);
// ¿Es del libro? Si lo que falla es el disco, un permiso, una carpeta o un nombre, el libro puede estar bien, y no se
// ofrece quitarlo.
bool isBookFault(IssueType type);

} // namespace libros
