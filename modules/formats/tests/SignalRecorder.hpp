// Anota las señales que llegan de otros hilos, en el hilo de la prueba. QSignalSpy no sirve
// para eso: se conecta directamente, así que anota en el hilo que emite, y su `wait` no cuenta
// las que hayan llegado antes de llamarlo.
#pragma once

#include <QObject>
#include <QTest>

#include <functional>
#include <tuple>
#include <type_traits>
#include <vector>

namespace libros::test {

template<typename... Args>
class SignalRecorder {
public:
    template<typename Sender>
    SignalRecorder(const Sender *sender, void (Sender::*signal)(Args...))
    {
        // El contexto es un objeto de este hilo: la conexión pasa por su cola de sucesos.
        QObject::connect(
            sender, signal, &context_,
            [this](const std::decay_t<Args> &...args) { calls_.emplace_back(args...); }, Qt::QueuedConnection);
    }

    SignalRecorder(const SignalRecorder &) = delete;
    SignalRecorder &operator=(const SignalRecorder &) = delete;

    // Espera a que haya alguna, también si ya había llegado.
    bool wait(int ms = 20000) const
    {
        return QTest::qWaitFor([this] { return !calls_.empty(); }, ms);
    }

    bool isEmpty() const { return calls_.empty(); }
    int size() const { return int(calls_.size()); }
    void clear() { calls_.clear(); }
    const std::vector<std::tuple<std::decay_t<Args>...>> &all() const { return calls_; }
    const std::tuple<std::decay_t<Args>...> &first() const { return calls_.front(); }
    const std::tuple<std::decay_t<Args>...> &last() const { return calls_.back(); }

private:
    QObject context_;
    std::vector<std::tuple<std::decay_t<Args>...>> calls_;
};

template<typename Sender, typename... Args>
SignalRecorder(const Sender *, void (Sender::*)(Args...)) -> SignalRecorder<Args...>;

} // namespace libros::test
