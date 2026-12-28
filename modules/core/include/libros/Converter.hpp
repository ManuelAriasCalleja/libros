// El programa que convierte los libros: el «ebook-convert» de Calibre, si el usuario lo tiene instalado.
// Aquí se busca y se ejecuta; qué se convierte y dónde se guarda lo decide `Convert`.
#pragma once

#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <optional>

namespace libros {

struct Converter {
    QString program;
    QString flatpakApp; // si está instalado con Flatpak: entonces `program` es «flatpak»
};

// Dónde se busca, lo que más manda primero.
struct ConverterPlaces {
    QStringList programs; // rutas completas del conversor
    QStringList flatpaks; // lo que deja Flatpak al instalar Calibre; el nombre es el de la aplicación
    QString flatpak; // el propio Flatpak; vacío si no está
};
ConverterPlaces systemConverterPlaces();
std::optional<Converter> findConverter(const ConverterPlaces &places);

// El que haya en este ordenador.
std::optional<Converter> installedConverter();
using ConverterFinder = std::function<std::optional<Converter>()>;

struct ConversionJob {
    QString source;
    QString target;
    QString workFolder; // para lo que necesite escribir mientras tanto; la borra quien llama
    QString title;
    QString authors; // separados por « & »
    QString authorSort; // los mismos, como se ordenan
};

enum class ConversionResult { Ok, Failed, Protected, NoSpace, NotStarted, Cancelled };

// Espera a que acabe. `percent` va de 0 a 100. No usa la configuración ni los complementos que el usuario
// tenga en su Calibre, ni los cambia.
ConversionResult runConverter(const Converter &converter, const ConversionJob &job,
    const std::atomic<bool> *cancel = nullptr, const std::function<void(int percent)> &progress = {});

} // namespace libros
