// Un libro en la vista de portadas: la portada, el título y el autor.
#pragma once

#include <QStyledItemDelegate>

namespace libros {

class CoverDelegate : public QStyledItemDelegate {
    Q_OBJECT

public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

    // Todo crece con la letra (I-8).
    static QSize cellSize(const QFontMetrics &metrics);
};

} // namespace libros
