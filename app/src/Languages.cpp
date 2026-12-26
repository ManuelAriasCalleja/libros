#include "Languages.hpp"

#include <QStringList>

#include <algorithm>

namespace libros {

const QList<InterfaceLanguage> &interfaceLanguages()
{
    static const QList<InterfaceLanguage> languages {
        { QStringLiteral("es"), QStringLiteral("Español"), QLocale(QLocale::Spanish, QLocale::Spain) },
        { QStringLiteral("en"), QStringLiteral("English"), QLocale(QLocale::English) },
        { QStringLiteral("de"), QStringLiteral("Deutsch"), QLocale(QLocale::German) },
        { QStringLiteral("fr"), QStringLiteral("Français"), QLocale(QLocale::French) },
        { QStringLiteral("it"), QStringLiteral("Italiano"), QLocale(QLocale::Italian) },
        { QStringLiteral("pt"), QStringLiteral("Português"), QLocale(QLocale::Portuguese, QLocale::Brazil) },
    };
    return languages;
}

const InterfaceLanguage &interfaceLanguage(const QString &chosen, const QString &system)
{
    static const QStringList spanish { QStringLiteral("ca"), QStringLiteral("gl"), QStringLiteral("eu"),
        QStringLiteral("ast"), QStringLiteral("an") };
    const QList<InterfaceLanguage> &all = interfaceLanguages();
    const auto find = [&](const QString &code) {
        return std::find_if(all.cbegin(), all.cend(), [&](const InterfaceLanguage &l) { return l.code == code; });
    };
    if (const auto it = find(chosen); it != all.cend())
        return *it;
    const QString language = system.section(QLatin1Char('_'), 0, 0);
    if (const auto it = find(spanish.contains(language) ? QStringLiteral("es") : language); it != all.cend())
        return *it;
    return *find(QStringLiteral("en"));
}

} // namespace libros
