#include "Settings.hpp"

#include <QStandardPaths>

#include <algorithm>

namespace libros {

Settings::Settings(const QString &file)
    : settings_(file.isEmpty()
              ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + QStringLiteral("/ajustes.ini")
              : file,
          QSettings::IniFormat)
{
}

QString Settings::language() const { return settings_.value(QStringLiteral("idioma")).toString(); }
void Settings::setLanguage(const QString &code) { settings_.setValue(QStringLiteral("idioma"), code); }
int Settings::fontSize() const
{
    const int points = settings_.value(QStringLiteral("letra"), 0).toInt();
    return points <= 0 ? 0 : std::clamp(points, minimumFontSize, maximumFontSize);
}
void Settings::setFontSize(int points) { settings_.setValue(QStringLiteral("letra"), points); }
int Settings::coverZoom() const
{
    return std::clamp(
        settings_.value(QStringLiteral("tamano_portadas"), 100).toInt(), minimumCoverZoom, maximumCoverZoom);
}
void Settings::setCoverZoom(int percent)
{
    settings_.setValue(QStringLiteral("tamano_portadas"), std::clamp(percent, minimumCoverZoom, maximumCoverZoom));
}
bool Settings::coverView() const { return settings_.value(QStringLiteral("portadas"), true).toBool(); }
void Settings::setCoverView(bool on) { settings_.setValue(QStringLiteral("portadas"), on); }
int Settings::sortOrder() const { return settings_.value(QStringLiteral("orden"), 0).toInt(); }
void Settings::setSortOrder(int order) { settings_.setValue(QStringLiteral("orden"), order); }
QString Settings::viewer(const QString &format) const
{
    return settings_.value(QStringLiteral("abrir_con/") + format).toString();
}
void Settings::setViewer(const QString &format, const QString &id)
{
    const QString key = QStringLiteral("abrir_con/") + format;
    if (id.isEmpty())
        settings_.remove(key);
    else
        settings_.setValue(key, id);
}
QString Settings::conversionFolder() const { return settings_.value(QStringLiteral("carpeta_convertidos")).toString(); }
void Settings::setConversionFolder(const QString &folder)
{
    settings_.setValue(QStringLiteral("carpeta_convertidos"), folder);
}
QByteArray Settings::geometry() const { return settings_.value(QStringLiteral("ventana")).toByteArray(); }
void Settings::setGeometry(const QByteArray &data) { settings_.setValue(QStringLiteral("ventana"), data); }
QByteArray Settings::splitter() const { return settings_.value(QStringLiteral("paneles")).toByteArray(); }
void Settings::setSplitter(const QByteArray &data) { settings_.setValue(QStringLiteral("paneles"), data); }

} // namespace libros
