#include "LanguageNames.hpp"

#include <QCoreApplication>
#include <QHash>
#include <QLocale>

namespace libros {

QString languageName(const QString &code)
{
    static const QHash<QString, const char *> names {
        { QStringLiteral("es"), QT_TRANSLATE_NOOP("Language", "Español") },
        { QStringLiteral("en"), QT_TRANSLATE_NOOP("Language", "Inglés") },
        { QStringLiteral("ca"), QT_TRANSLATE_NOOP("Language", "Catalán") },
        { QStringLiteral("gl"), QT_TRANSLATE_NOOP("Language", "Gallego") },
        { QStringLiteral("eu"), QT_TRANSLATE_NOOP("Language", "Euskera") },
        { QStringLiteral("fr"), QT_TRANSLATE_NOOP("Language", "Francés") },
        { QStringLiteral("de"), QT_TRANSLATE_NOOP("Language", "Alemán") },
        { QStringLiteral("it"), QT_TRANSLATE_NOOP("Language", "Italiano") },
        { QStringLiteral("pt"), QT_TRANSLATE_NOOP("Language", "Portugués") },
        { QStringLiteral("la"), QT_TRANSLATE_NOOP("Language", "Latín") },
        { QStringLiteral("ru"), QT_TRANSLATE_NOOP("Language", "Ruso") },
        { QStringLiteral("nl"), QT_TRANSLATE_NOOP("Language", "Neerlandés") },
    };
    if (const char *name = names.value(code))
        return QCoreApplication::translate("Language", name);
    const QLocale locale(code);
    if (locale.language() == QLocale::C)
        return code;
    QString name = locale.nativeLanguageName();
    if (name.isEmpty())
        return code;
    name[0] = name[0].toUpper();
    return name;
}

QString formatName(const QString &format) { return format.toUpper(); }

} // namespace libros
