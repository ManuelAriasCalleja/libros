// Los eReaders conectados al ordenador: cuáles hay, qué formatos abre cada uno y en qué carpeta
// guarda los libros. Se reconocen por las carpetas que lleva cada marca.
//
// Solo los que el sistema ve como un disco. Los que se conectan por MTP, como los Kindle más
// recientes, no tienen una ruta en la que escribir.
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

namespace libros {

// Un disco, tal como lo da el sistema.
struct Volume {
    QString root;
    QString label;
    bool removable = false;
    bool readOnly = false;
    qint64 freeBytes = -1; // -1 si no se sabe
};

// Los que hay montados, sin el del sistema ni los de red.
QList<Volume> mountedVolumes();
using VolumeLister = std::function<QList<Volume>()>;

enum class DeviceKind { Kindle, Kobo, PocketBook, Tolino, Nook, Other };

struct Device {
    DeviceKind kind = DeviceKind::Other;
    QString name; // el de la marca; si no se reconoce, el del disco
    QString root;
    QString folder; // dentro de `root`; puede no existir todavía
    qint64 freeBytes = -1;
};

// Un disco extraíble de marca desconocida también vale, como `Other`: puede ser un eReader. Uno
// fijo, solo si se reconoce.
std::optional<Device> identifyDevice(const Volume &volume);

// Los formatos que abre, del más cómodo al menos.
QStringList deviceFormats(DeviceKind kind);

// «Título - Autor», sin extensión y sin nada que no admita el disco de un eReader (FAT).
QString deviceFileName(const QString &title, const QString &authors);

} // namespace libros
