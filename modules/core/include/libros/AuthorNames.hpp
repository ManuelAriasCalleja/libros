// Nombres de autor (M-5): «Asimov, Isaac» e «Isaac Asimov» son la misma persona.
#pragma once

#include <QString>
#include <QStringList>

namespace libros {

struct AuthorName {
    QString display; // «Isaac Asimov»
    QString sort;    // «Asimov, Isaac»
    QString key;     // «isaac asimov»: con ella se decide si dos nombres son la misma persona
    bool isEmpty() const { return key.isEmpty(); }
};

// `fileAs` es el nombre para ordenar que trae el epub (opf:file-as); se usa si corresponde
// al mismo nombre.
AuthorName parseAuthor(const QString &raw, const QString &fileAs = {});

// Separa «Ana Uno & B. C. Dos; Eva D. Tres» en autores. No separa por « y »: en
// «Ana y Luis Ferrán» daría un autor sin apellido.
QStringList splitAuthors(const QString &raw);

// «Desconocido», «Unknown»...: no es un autor, es que falta el dato.
bool isPlaceholderAuthor(const QString &key);

// ¿Tiene forma de «Apellido, Nombre»? Un artículo detrás de la coma indica que es un título.
bool looksInverted(const QString &text);

} // namespace libros
