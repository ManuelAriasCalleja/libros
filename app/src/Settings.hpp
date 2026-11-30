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

    QString language() const; // «es», «en» o vacío: el del sistema
    void setLanguage(const QString &code);
    int fontSize() const; // puntos; 0: el del sistema
    void setFontSize(int points);
    bool coverView() const;
    void setCoverView(bool on);
    int sortOrder() const;
    void setSortOrder(int order);
    QByteArray geometry() const;
    void setGeometry(const QByteArray &data);
    QByteArray splitter() const;
    void setSplitter(const QByteArray &data);

private:
    QSettings settings_;
};

} // namespace libros
