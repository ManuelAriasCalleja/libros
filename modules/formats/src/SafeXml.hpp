// XML que no es de fiar: el de dentro de los libros. Lo pasa a texto con la codificación que de verdad
// tiene, arregla los defectos corrientes y no se deja tumbar por los que están hechos a propósito.
#pragma once

#include <QByteArray>
#include <QString>
#include <QXmlStreamReader>

namespace libros::formats {

// El texto de un XML. `partial`: es solo el principio de un fichero, y el final puede estar cortado.
QString decodeXml(const QByteArray &data, bool partial = false);

// Un lector de XML con las entidades de HTML, sin espacios de nombres (los prefijos varían y a veces no
// se declaran) y con un tope de anidamiento.
class SafeXml : public QXmlStreamReader {
public:
    // Con más atributos de los que tiene sentido en un elemento, no se lee: Qt los compara todos entre sí.
    explicit SafeXml(const QString &text);

    QString localName() const; // sin el prefijo
    // El valor de un atributo, por su nombre sin prefijo ni mayúsculas.
    QString attribute(const char *name) const;
    // El texto del elemento y de lo que tenga dentro, hasta su final. El de Qt es recursivo, y con un
    // libro hecho a propósito desborda la pila y tira el programa.
    QString elementText(qsizetype maximum = 64 * 1024);

private:
    class Entities;
    static QXmlStreamEntityResolver *entities();
};

} // namespace libros::formats
