// Un libro en la vista de portadas: la portada, el título y el autor.
#pragma once

#include <QSize>
#include <QStyledItemDelegate>

namespace libros {

class CoverDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

    // El tamaño de las portadas es aparte del de la letra; el texto de debajo crece con la letra (I-8).
    void setCoverHeight(int height) { coverHeight_ = height; }
    QSize coverSize() const { return { coverHeight_ * 2 / 3, coverHeight_ }; }
    QSize cellSize(const QFontMetrics &metrics) const;

private:
    int coverHeight_ = 160;
};

} // namespace libros
