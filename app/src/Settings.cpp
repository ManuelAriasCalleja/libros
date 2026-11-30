#include "Settings.hpp"

#include <QStandardPaths>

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
int Settings::fontSize() const { return settings_.value(QStringLiteral("letra"), 0).toInt(); }
void Settings::setFontSize(int points) { settings_.setValue(QStringLiteral("letra"), points); }
bool Settings::coverView() const { return settings_.value(QStringLiteral("portadas"), true).toBool(); }
void Settings::setCoverView(bool on) { settings_.setValue(QStringLiteral("portadas"), on); }
int Settings::sortOrder() const { return settings_.value(QStringLiteral("orden"), 0).toInt(); }
void Settings::setSortOrder(int order) { settings_.setValue(QStringLiteral("orden"), order); }
QByteArray Settings::geometry() const { return settings_.value(QStringLiteral("ventana")).toByteArray(); }
void Settings::setGeometry(const QByteArray &data) { settings_.setValue(QStringLiteral("ventana"), data); }
QByteArray Settings::splitter() const { return settings_.value(QStringLiteral("paneles")).toByteArray(); }
void Settings::setSplitter(const QByteArray &data) { settings_.setValue(QStringLiteral("paneles"), data); }

} // namespace libros
