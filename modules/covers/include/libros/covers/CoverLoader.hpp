// Portadas en miniatura (M-7): las saca del libro, o de la carpeta si las puso Calibre, y las
// guarda en la caché del programa, nunca junto a los libros.
#pragma once

#include "libros/FormatReader.hpp"
#include "libros/Store.hpp"

#include <QImage>
#include <QObject>
#include <QSize>

#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace libros::covers {

class CoverLoader : public QObject {
    Q_OBJECT

public:
    // Tamaño máximo de las miniaturas: el de las portadas más grandes de la lista en una pantalla densa.
    static constexpr QSize thumbnailSize { 480, 720 };

    CoverLoader(const QString &cacheFolder, std::shared_ptr<const ReaderRegistry> readers, QObject *parent = nullptr);
    ~CoverLoader() override;

    static QString defaultCacheFolder();

    // Responde con `ready`, aunque no haya portada. Se atiende antes lo último pedido, que es
    // lo que se está viendo; si se pide mucho de golpe, lo más antiguo se olvida y llega `dropped`.
    void request(qint64 workId, const FileLocation &file);

    // La portada, sin hilos: de la caché o del libro. Nula si no hay.
    QImage load(const FileLocation &file) const;

    // Borra de la caché lo que hace más tiempo que se hizo, hasta que quepa en `maximum` octetos.
    static void trim(const QString &cacheFolder, qint64 maximum);

signals:
    void ready(qint64 workId, const QImage &image);
    void dropped(qint64 workId);

private:
    struct Job {
        qint64 workId;
        FileLocation file;
    };
    void run();
    QImage extract(const FileLocation &file, bool &certain) const;
    // `suffix`: lo que lleva el nombre detrás de la huella.
    QString cachePath(const FileLocation &file, const QString &suffix) const;

    QString folder_;
    std::shared_ptr<const ReaderRegistry> readers_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<Job> pending_;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

} // namespace libros::covers
