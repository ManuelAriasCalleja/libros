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
    // No es una copia: es el catálogo que había antes de recuperar una.
    bool aside = false;
};

class Backups {
public:
    explicit Backups(const QString &catalogPath);

    QString folder() const { return folder_; }
    // De la más reciente a la más antigua, con los catálogos que se han ido apartando.
    QList<Backup> list() const;
    // ¿Hay alguna copia?
    bool hasAny() const { return !copies().isEmpty(); }
    // ¿Toca? Una al día como mucho, y solo si el catálogo ha cambiado desde la última.
    bool isDue(const QDateTime &now) const;
    // Hace una copia, la comprueba y retira las que sobran. Devuelve su ruta, o nada si se ha
    // cancelado o si otro programa está haciendo otra. Si falla, no se retira ninguna.
    QString make(Store &store, const QDateTime &now, const std::atomic<bool> *cancel = nullptr);

    // Pone una copia (o un catálogo apartado) en el lugar del catálogo, que tiene que estar cerrado.
    // El de ahora no se borra: se aparta, siempre con otro nombre, y se devuelve dónde. En ningún
    // momento deja de haber un catálogo en su sitio.
    QString restore(const QString &backup) const;

private:
    QList<Backup> copies() const;
    QList<Backup> asides() const;
    void rotate(const QDateTime &now) const;

    QString catalog_;
    QString folder_;
};

} // namespace libros
