// Un panel que solo se desplaza hacia abajo, y que no se deja estrechar más que su contenido: como
// no tiene barra horizontal, lo que no cupiera quedaría cortado sin que se notara.
#pragma once

#include <QEvent>
#include <QLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>

namespace libros {

class VerticalScrollArea : public QScrollArea {
public:
    explicit VerticalScrollArea(QWidget *parent = nullptr)
        : QScrollArea(parent)
    {
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        // Al acabar la recolocación en curso, no en medio.
        fit_.setSingleShot(true);
        fit_.setInterval(0);
        connect(&fit_, &QTimer::timeout, this, &VerticalScrollArea::fitWidth);
    }

protected:
    bool eventFilter(QObject *object, QEvent *event) override
    {
        // El contenido cambia con la letra, con el idioma y con los datos.
        if (object == widget() && (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest))
            fit_.start();
        return QScrollArea::eventFilter(object, event);
    }

    void changeEvent(QEvent *event) override
    {
        QScrollArea::changeEvent(event);
        if (event->type() == QEvent::StyleChange || event->type() == QEvent::FontChange)
            fit_.start();
    }

private:
    void fitWidth()
    {
        if (!widget())
            return;
        const int bar = verticalScrollBar()->sizeHint().width();
        const int width = widget()->minimumSizeHint().width() + bar + 2 * frameWidth();
        if (width != minimumWidth())
            setMinimumWidth(width);
        // Si el contenido cambia de tamaño mientras se está recolocando (al aparecer la barra, por
        // ejemplo), Qt puede dejar lo de dentro colocado para el tamaño de antes, y entonces se
        // corta por la derecha.
        QLayout *layout = widget()->layout();
        if (layout && layout->geometry() != widget()->contentsRect())
            layout->setGeometry(widget()->contentsRect());
    }

    QTimer fit_;
};

} // namespace libros
