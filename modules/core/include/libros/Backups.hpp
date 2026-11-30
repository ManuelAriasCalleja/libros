// Copias de seguridad del catálogo (NF-9): comprimidas, comprobadas y con rotación, en la carpeta
// «copias» que hay junto al catálogo.
#pragma once

#include <QDateTime>
#include <QList>
#include <QString>

#include <atomic>

namespace libros {

class Store;

struct Backup {
    QString path;
    QDateTime when;
    qint64 bytes = 0;
};

class Backups {
public:
    explicit Backups(const QString &catalogPath);

    QString folder() const { return folder_; }
    // De la más reciente a la más antigua.
    QList<Backup> list() const;
    // ¿Toca? Una al día como mucho, y solo si el catálogo ha cambiado desde la última.
    bool isDue(const QDateTime &now) const;
    // Hace una copia, la comprueba y retira las que sobran. Devuelve su ruta, o nada si se ha
    // cancelado o si otro programa está haciendo otra. Si falla, no se retira ninguna.
    QString make(Store &store, const QDateTime &now, const std::atomic<bool> *cancel = nullptr);

    // Pone una copia en el lugar del catálogo, que tiene que estar cerrado. El de ahora no se
    // borra: se aparta, y se devuelve dónde.
    QString restore(const QString &backup) const;

private:
    void rotate() const;

    QString catalog_;
    QString folder_;
};

} // namespace libros
