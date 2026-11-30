// La portada de un libro, o una inventada con el título y el autor si no tiene (M-7).
#pragma once

#include <QPainter>
#include <QPixmap>
#include <QRect>
#include <QString>

namespace libros {

// Pinta la portada dentro de `box`, sin deformarla y apoyada abajo.
void paintCover(QPainter &painter, const QRect &box, const QPixmap &cover);
// `pending`: todavía no se sabe si tiene portada.
void paintPlaceholder(
    QPainter &painter, const QRect &box, const QString &title, const QString &author, bool pending = false);

} // namespace libros
