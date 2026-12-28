// Los ajustes de la ventana. Están en el directorio estándar de configuración, aparte del
// catálogo: borrarlos no pierde nada de los libros.
#pragma once

#include <QSettings>
#include <QString>

namespace libros {

class Settings {
public:
    // Con una ruta, para las pruebas.
    explicit Settings(const QString &file = {});

    QString language() const; // el código de uno de `interfaceLanguages`, o vacío: el del sistema
    void setLanguage(const QString &code);
    int fontSize() const; // puntos; 0: el del sistema
    void setFontSize(int points);
    // El tamaño de las portadas en la lista, en tanto por ciento; no depende de la letra.
    static constexpr int minimumFontSize = 7;
    static constexpr int maximumFontSize = 32;
    static constexpr int minimumCoverZoom = 50;
    static constexpr int maximumCoverZoom = 200;
    int coverZoom() const;
    void setCoverZoom(int percent);
    bool coverView() const;
    void setCoverView(bool on);
    int sortOrder() const;
    void setSortOrder(int order);
    // El programa con el que el usuario quiere abrir un formato; vacío: el más adecuado.
    QString viewer(const QString &format) const;
    void setViewer(const QString &format, const QString &id);
    // Donde se guardaron los últimos libros convertidos; vacía si no se ha convertido ninguno.
    QString conversionFolder() const;
    void setConversionFolder(const QString &folder);
    QByteArray geometry() const;
    void setGeometry(const QByteArray &data);
    QByteArray splitter() const;
    void setSplitter(const QByteArray &data);

private:
    QSettings settings_;
};

} // namespace libros
