#include "CoverDelegate.hpp"

#include "BookModel.hpp"
#include "CoverPainter.hpp"

#include <QPainter>
#include <QTextLayout>

#include <algorithm>

namespace libros {

namespace {

constexpr int margin = 8;

// Dos líneas como mucho; si no cabe, la segunda acaba en puntos suspensivos.
void drawTwoLines(QPainter &painter, const QRect &box, const QString &text)
{
    const QFontMetrics metrics = painter.fontMetrics();
    QTextLayout layout(text, painter.font());
    QTextOption option;
    option.setWrapMode(QTextOption::WordWrap);
    layout.setTextOption(option);
    layout.beginLayout();
    const QTextLine first = layout.createLine();
    if (first.isValid())
        layout.lineAt(0).setLineWidth(box.width());
    layout.endLayout();
    if (!first.isValid())
        return;
    const qsizetype cut = first.textLength();
    const QRect line(box.left(), box.top(), box.width(), metrics.height());
    const QString head = text.left(cut).trimmed();
    const QString tail = text.mid(cut).trimmed();
    painter.drawText(line, Qt::AlignHCenter | Qt::AlignTop, metrics.elidedText(head, Qt::ElideRight, box.width()));
    if (!tail.isEmpty())
        painter.drawText(line.translated(0, metrics.height()), Qt::AlignHCenter | Qt::AlignTop,
            metrics.elidedText(tail, Qt::ElideRight, box.width()));
}

} // namespace

QSize CoverDelegate::cellSize(const QFontMetrics &metrics) const
{
    const QSize cover = coverSize();
    // Con las portadas pequeñas y la letra grande, que aún quepa algo del título.
    const int width = std::max(cover.width(), metrics.height() * 5);
    return { width + 4 * margin, cover.height() + metrics.height() * 3 + 4 * margin };
}

QSize CoverDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const
{
    return cellSize(option.fontMetrics);
}

void CoverDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    painter->save();
    const QRect cell = option.rect.adjusted(margin / 2, margin / 2, -margin / 2, -margin / 2);
    const bool selected = option.state & QStyle::State_Selected;
    if (selected || (option.state & QStyle::State_MouseOver)) {
        QColor background = option.palette.color(QPalette::Highlight);
        if (!selected)
            background.setAlpha(40);
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        painter->setBrush(background);
        painter->drawRoundedRect(cell, 6, 6);
        painter->setRenderHint(QPainter::Antialiasing, false);
    }

    const QSize cover = coverSize();
    const QRect box(cell.left() + (cell.width() - cover.width()) / 2, cell.top() + margin / 2, cover.width(),
        cover.height());
    const QString title = index.data(BookModel::TitleRole).toString();
    const QString author = index.data(BookModel::AuthorRole).toString();
    const QPixmap pixmap = index.data(BookModel::CoverRole).value<QPixmap>();
    if (!pixmap.isNull())
        paintCover(*painter, box, pixmap);
    else
        paintPlaceholder(*painter, box, title, author, index.data(BookModel::CoverPendingRole).toBool());

    painter->setFont(option.font);
    painter->setPen(option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text));
    const QRect text(cell.left() + margin / 2, box.bottom() + margin, cell.width() - margin,
        option.fontMetrics.height() * 3);
    drawTwoLines(*painter, text, title);
    if (!selected)
        painter->setPen(option.palette.color(QPalette::PlaceholderText));
    painter->drawText(text.translated(0, 2 * option.fontMetrics.height()), Qt::AlignHCenter | Qt::AlignTop,
        option.fontMetrics.elidedText(author, Qt::ElideRight, text.width()));

    // Con el teclado se tiene que ver dónde se está.
    if (option.state & QStyle::State_HasFocus) {
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(option.palette.color(QPalette::Highlight), 2));
        painter->drawRoundedRect(cell, 6, 6);
    }
    painter->restore();
}

} // namespace libros
