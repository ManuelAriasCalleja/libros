// Control y la rueda del ratón, en cualquier parte de una ventana. Se mira en toda la aplicación
// porque si no cada lista se quedaría con la rueda para ella.
#pragma once

#include <QObject>
#include <QWidget>

#include <functional>

namespace libros {

class WheelZoom : public QObject {
    Q_OBJECT

public:
    // `zoom` recibe lo que hay debajo del ratón y los pasos: positivos, más grande.
    WheelZoom(QWidget *window, std::function<void(QWidget *under, int steps)> zoom);

protected:
    bool eventFilter(QObject *object, QEvent *event) override;

private:
    QWidget *window_;
    std::function<void(QWidget *under, int steps)> zoom_;
    int pending_ = 0; // de las ruedas finas y los paneles táctiles llegan fracciones de paso
};

} // namespace libros
