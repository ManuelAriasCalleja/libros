#include "CoverPainter.hpp"

#include "libros/Hash.hpp"

#include <QFontMetrics>
#include <QGuiApplication>
#include <QPaintDevice>
#include <QPalette>
#include <QPixmapCache>
#include <QTextOption>

#include <algorithm>

namespace libros {

namespace {

// Al pintar, Qt solo mezcla los puntos vecinos: reducida a menos de la mitad, la portada saldría
// rota. Esas se reducen bien una vez y se guardan.
QPixmap reduced(const QPixmap &cover, const QSize &size)
{
    if (size.isEmpty() || size.width() * 2 >= cover.width())
        return cover;
    const QString key = QStringLiteral("portada-%1-%2").arg(cover.cacheKey()).arg(size.width());
    QPixmap out;
    if (!QPixmapCache::find(key, &out)) {
        out = cover.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        QPixmapCache::insert(key, out);
    }
    return out;
}

} // namespace

void paintCover(QPainter &painter, const QRect &box, const QPixmap &cover)
{
    const QSize size = cover.size().scaled(box.size(), Qt::KeepAspectRatio);
    const QRect target(box.left() + (box.width() - size.width()) / 2, box.bottom() + 1 - size.height(), size.width(),
        size.height());
    painter.save();
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawPixmap(target, reduced(cover, size * painter.device()->devicePixelRatioF()));
    QColor edge = QGuiApplication::palette().color(QPalette::WindowText);
    edge.setAlpha(50);
    painter.setPen(edge);
    painter.setBrush(Qt::NoBrush); // si no, el marco se rellenaría y taparía la portada
    painter.drawRect(target.adjusted(0, 0, -1, -1));
    painter.restore();
}

void paintPlaceholder(QPainter &painter, const QRect &box, const QString &title, const QString &author, bool pending)
{
    painter.save();
    if (pending) {
        QColor gray = QGuiApplication::palette().color(QPalette::WindowText);
        gray.setAlpha(18);
        painter.fillRect(box, gray);
        painter.restore();
        return;
    }
    // Cada libro, siempre del mismo color (el qHash de Qt cambia en cada ejecución). Oscuro y con letra clara: se lee igual con el tema
    // claro que con el oscuro.
    const QByteArray name = (title + author).toUtf8();
    const QColor background = QColor::fromHsl(int(xxh64(name.constData(), size_t(name.size())) % 360), 90, 75);
    painter.fillRect(box, background);
    painter.fillRect(QRect(box.left(), box.top(), std::max(3, box.width() / 22), box.height()), background.darker(140));

    const int margin = std::max(6, box.width() / 11);
    const QRect inner = box.adjusted(margin + box.width() / 22, margin, -margin, -margin);
    QFont font = painter.font();
    font.setPixelSize(std::max(9, box.width() / 9));
    font.setBold(true);
    painter.setFont(font);
    painter.setPen(QColor(255, 255, 255, 235));
    const QRect titleBox(inner.left(), inner.top(), inner.width(), inner.height() * 2 / 3);
    painter.setClipRect(inner);
    // Por palabras; solo se parte una si es más ancha que la portada.
    QTextOption wrap(Qt::AlignLeft | Qt::AlignTop);
    wrap.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    painter.drawText(QRectF(titleBox), title, wrap);
    font.setBold(false);
    font.setPixelSize(std::max(8, box.width() / 11));
    painter.setFont(font);
    painter.setPen(QColor(255, 255, 255, 190));
    const QRect authorBox(inner.left(), titleBox.bottom(), inner.width(), inner.bottom() - titleBox.bottom());
    wrap.setAlignment(Qt::AlignLeft | Qt::AlignBottom);
    painter.drawText(QRectF(authorBox), author, wrap);
    painter.restore();
}

} // namespace libros
