#include "WheelZoom.hpp"

#include <QCoreApplication>
#include <QWheelEvent>

#include <utility>

namespace libros {

WheelZoom::WheelZoom(QWidget *window, std::function<void(QWidget *under, int steps)> zoom)
    : QObject(window)
    , window_(window)
    , zoom_(std::move(zoom))
{
    QCoreApplication::instance()->installEventFilter(this);
}

bool WheelZoom::eventFilter(QObject *object, QEvent *event)
{
    if (event->type() != QEvent::Wheel || !object->isWidgetType())
        return false;
    auto *under = static_cast<QWidget *>(object);
    auto *wheel = static_cast<QWheelEvent *>(event);
    // Solo en esta ventana: un diálogo abierto encima no es cosa suya.
    if (under->window() != window_ || !(wheel->modifiers() & Qt::ControlModifier)) {
        pending_ = 0;
        return false;
    }
    const int delta = wheel->angleDelta().y();
    if ((delta > 0) != (pending_ > 0))
        pending_ = 0;
    pending_ += delta;
    const int steps = pending_ / QWheelEvent::DefaultDeltasPerStep;
    pending_ -= steps * QWheelEvent::DefaultDeltasPerStep;
    // Si no se aceptara, Qt se lo iría ofreciendo a lo que hay detrás y contaría varias veces.
    event->accept();
    if (steps != 0)
        zoom_(under, steps);
    return true;
}

} // namespace libros
