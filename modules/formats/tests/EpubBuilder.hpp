// Epubs hechos al vuelo para las pruebas, buenos y estropeados: así el corpus no depende de
// libros con derechos de autor.
#pragma once

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

namespace libros::test {

class ZipBuilder {
public:
    ZipBuilder &add(const QString &name, const QByteArray &data, bool deflate = true);
    QByteArray build() const;

private:
    QList<QPair<QString, QByteArray>> files_;
    QList<bool> deflate_;
};

struct EpubOptions {
    QString version = QStringLiteral("2.0");
    QByteArray metadata; // lo de dentro de <metadata>
    QByteArray manifest;
    QByteArray guide;
    QString opfPath = QStringLiteral("OEBPS/content.opf");
    bool container = true;
    QByteArray encryption;
    QByteArray cover;   // la imagen de OEBPS/img/portada.jpg, si no vale la de relleno
    QByteArray padding; // contenido distinto para que dos epub no sean idénticos
};

QByteArray makeEpub(const EpubOptions &options);
QByteArray simpleEpub(const QString &title, const QString &author, const QByteArray &padding = {});

} // namespace libros::test
