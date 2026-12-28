#include "DesktopEntries.hpp"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QLocale>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>

#include <algorithm>
#include <array>

namespace libros {

namespace {

// Los más grandes, con su nombre en cien idiomas, no llegan a 40 KB.
constexpr qint64 largestFile = 1024 * 1024;

// Recorre las parejas «clave=valor» de un fichero de freedesktop.org, sin convertir nada: casi todo son
// traducciones a otros idiomas, y se leen cientos de ficheros con la ventana esperando.
template<typename Visit>
void readPairs(const QString &path, Visit visit)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QByteArray data = file.read(largestFile);
    const QByteArrayView all(data);
    QByteArrayView group;
    for (qsizetype start = 0, end = 0; start < all.size(); start = end + 1) {
        end = all.indexOf('\n', start);
        if (end < 0)
            end = all.size();
        const QByteArrayView line = all.sliced(start, end - start).trimmed();
        if (line.isEmpty() || line.front() == '#')
            continue;
        if (line.front() == '[' && line.back() == ']') {
            group = line.sliced(1).chopped(1);
            continue;
        }
        const qsizetype equals = line.indexOf('=');
        if (equals > 0)
            visit(group, line.first(equals).trimmed(), line.sliced(equals + 1).trimmed());
    }
}

// Los escapes de cualquier valor: \s, \n, \t, \r y \\.
QString unescaped(const QString &value)
{
    QString out;
    for (qsizetype i = 0; i < value.size(); ++i) {
        if (value[i] != QLatin1Char('\\') || i + 1 == value.size()) {
            out += value[i];
            continue;
        }
        const QChar c = value[++i];
        if (c == QLatin1Char('s'))
            out += QLatin1Char(' ');
        else if (c == QLatin1Char('n'))
            out += QLatin1Char('\n');
        else if (c == QLatin1Char('t'))
            out += QLatin1Char('\t');
        else if (c == QLatin1Char('r'))
            out += QLatin1Char('\r');
        else if (c == QLatin1Char('\\'))
            out += c;
        else
            out += QLatin1Char('\\') + QString(c);
    }
    return out;
}

QStringList listOf(const QString &value)
{
    QStringList items = value.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (QString &item : items)
        item = item.trimmed();
    return items;
}

// El programa de verdad, también si lo lanza `env` o Flatpak.
QString programOf(const QStringList &exec)
{
    qsizetype i = 0;
    if (programName(exec.value(0)) == QLatin1String("env")) {
        ++i;
        while (i < exec.size() && (exec[i].contains(QLatin1Char('=')) || exec[i].startsWith(QLatin1Char('-'))))
            ++i;
    }
    const QString program = programName(exec.value(i));
    if (program != QLatin1String("flatpak"))
        return program;
    for (const QString &argument : exec) {
        if (argument.startsWith(QLatin1String("--command=")))
            return programName(argument.section(QLatin1Char('='), 1));
    }
    // «flatpak run org.ejemplo.Lector»
    for (qsizetype j = i + 2; j < exec.size(); ++j) {
        if (!exec[j].startsWith(QLatin1Char('-')))
            return exec[j].section(QLatin1Char('.'), -1).toLower();
    }
    return program;
}

bool isFileCode(const QString &argument)
{
    return argument == QLatin1String("%f") || argument == QLatin1String("%F") || argument == QLatin1String("%u")
        || argument == QLatin1String("%U");
}

// Lo que se ejecuta de verdad, detrás de «env» y de sus variables. Si lleva opciones, no se sabe cuál es.
QString executableOf(const QStringList &exec)
{
    if (exec.first().section(QLatin1Char('/'), -1) != QLatin1String("env"))
        return exec.first();
    for (const QString &argument : exec.sliced(1)) {
        if (argument.startsWith(QLatin1Char('-')))
            break;
        if (!argument.contains(QLatin1Char('=')))
            return argument;
    }
    return exec.first();
}

} // namespace

QStringList splitExec(const QString &exec)
{
    QStringList out;
    QString current;
    bool quoted = false;
    bool any = false; // hay un argumento empezado, aunque sea vacío («""»)
    for (qsizetype i = 0; i < exec.size(); ++i) {
        const QChar c = exec[i];
        if (quoted && c == QLatin1Char('\\') && i + 1 < exec.size()) {
            current += exec[++i];
        } else if (c == QLatin1Char('"')) {
            quoted = !quoted;
            any = true;
        } else if (!quoted && c.isSpace()) {
            if (any)
                out << current;
            current.clear();
            any = false;
        } else {
            current += c;
            any = true;
        }
    }
    if (quoted)
        return {};
    if (any)
        out << current;
    return out;
}

DesktopEntries::Places DesktopEntries::systemPlaces()
{
    Places places;
    places.locale = QLocale().name();
    const QString list = QStringLiteral("mimeapps.list");
    QStringList names;
    const QStringList desktops
        = qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower().split(QLatin1Char(':'), Qt::SkipEmptyParts);
    for (const QString &desktop : desktops)
        names << desktop + QLatin1Char('-') + list;
    names << list;

    const QStringList configs = QStandardPaths::standardLocations(QStandardPaths::GenericConfigLocation);
    const QStringList datas = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    const QString userConfig = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString userData = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    for (const QString &folder : configs) {
        for (const QString &name : std::as_const(names))
            (folder == userConfig ? places.userLists : places.systemLists) << folder + QLatin1Char('/') + name;
    }
    for (const QString &folder : datas) {
        const QString applications = QDir::cleanPath(folder + QStringLiteral("/applications"));
        places.folders << applications;
        for (const QString &name : std::as_const(names))
            (folder == userData ? places.userLists : places.systemLists) << applications + QLatin1Char('/') + name;
    }
    return places;
}

DesktopEntries::DesktopEntries(const Places &places)
{
    QStringList hidden; // los que el usuario ha quitado, aunque estén instalados
    for (const QString &folder : places.folders) {
        QDirIterator it(folder, { QStringLiteral("*.desktop") }, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next();
            // «kde/okular.desktop» es «kde-okular.desktop». El de la primera carpeta tapa a los demás.
            const QString id = file.mid(folder.size() + 1).replace(QLatin1Char('/'), QLatin1Char('-'));
            if (entries_.contains(id) || hidden.contains(id))
                continue;
            if (std::optional<Entry> entry = readEntry(file, places.locale))
                entries_.insert(id, *std::move(entry));
            else
                hidden << id;
        }
    }
    for (const QString &list : places.userLists)
        readList(list, userDefaults_, true);
    for (const QString &list : places.systemLists)
        readList(list, systemDefaults_, false);
}

std::optional<DesktopEntries::Entry> DesktopEntries::readEntry(const QString &file, const QString &locale)
{
    Entry entry;
    entry.file = file;
    const QString language = locale.section(QLatin1Char('_'), 0, 0);
    const QByteArray localName = "Name[" + locale.toUtf8() + ']';
    const QByteArray languageName = "Name[" + language.toUtf8() + ']';
    const std::array<QByteArrayView, 11> wanted { "Type", "Hidden", "Terminal", localName, languageName, "Name", "Icon",
        "Exec", "TryExec", "Categories", "MimeType" };
    QHash<QByteArray, QString> values;
    readPairs(file, [&](QByteArrayView group, QByteArrayView key, QByteArrayView value) {
        if (group == QByteArrayView("Desktop Entry") && std::find(wanted.cbegin(), wanted.cend(), key) != wanted.cend())
            values.insert(key.toByteArray(), QString::fromUtf8(value));
    });
    const auto isTrue = [&](const char *key) { return values.value(key) == QLatin1String("true"); };
    // `NoDisplay` no importa: los de Okular para cada formato no salen en el menú, y son los que valen.
    if (values.value("Type") != QLatin1String("Application") || isTrue("Hidden") || isTrue("Terminal"))
        return std::nullopt;
    for (const QByteArray &key : { localName, languageName, QByteArray("Name") }) {
        if (entry.name.isEmpty())
            entry.name = unescaped(values.value(key));
    }
    entry.icon = unescaped(values.value("Icon"));
    entry.exec = splitExec(unescaped(values.value("Exec")));
    const QString tryExec = unescaped(values.value("TryExec"));
    if (entry.exec.isEmpty() || (!tryExec.isEmpty() && QStandardPaths::findExecutable(tryExec).isEmpty()))
        return std::nullopt;
    entry.program = programOf(entry.exec);
    entry.categories = listOf(values.value("Categories"));
    entry.mimeTypes = listOf(values.value("MimeType"));
    return entry;
}

void DesktopEntries::readList(const QString &file, Associations &defaults, bool user)
{
    readPairs(file, [&](QByteArrayView group, QByteArrayView type, QByteArrayView value) {
        Associations *associations = group == QByteArrayView("Default Applications") ? &defaults
            : group == QByteArrayView("Added Associations")                           ? &added_
            : user && group == QByteArrayView("Removed Associations")                 ? &removed_
                                                                                      : nullptr;
        if (!associations)
            return;
        QStringList ids = listOf(QString::fromUtf8(value));
        // Las listas van de la que más manda a la que menos: lo que añade una no lo quita otra de después.
        if (associations == &removed_)
            ids.removeIf([&](const QString &id) { return added_.value(QString::fromUtf8(type)).contains(id); });
        (*associations)[QString::fromUtf8(type)] += ids;
    });
}

QList<Viewer> DesktopEntries::viewers(const QString &format) const
{
    const QStringList types = mimeTypes(format);
    // El primero que esté instalado, del tipo principal si puede ser.
    const auto defaultOf = [&](const Associations &associations) {
        for (const QString &type : types) {
            const QStringList ids = associations.value(type);
            for (const QString &id : ids) {
                if (entries_.contains(id))
                    return id;
            }
        }
        return QString();
    };
    const QString userDefault = defaultOf(userDefaults_);
    const QString systemDefault = defaultOf(systemDefaults_);

    QList<Viewer> result;
    for (auto it = entries_.cbegin(); it != entries_.cend(); ++it) {
        const Entry &entry = it.value();
        const bool opens = it.key() == userDefault || opensUndeclared(entry.program, format)
            || std::any_of(types.cbegin(), types.cend(), [&](const QString &type) {
                   return (entry.mimeTypes.contains(type) || added_.value(type).contains(it.key()))
                       && !removed_.value(type).contains(it.key());
               });
        // Un lanzador puede sobrevivir a su programa.
        if (!opens || QStandardPaths::findExecutable(executableOf(entry.exec)).isEmpty())
            continue;
        result.append({ it.key(), entry.name, entry.program, entry.categories,
            it.key() == userDefault         ? Viewer::Default::User
                : it.key() == systemDefault ? Viewer::Default::Distribution
                                            : Viewer::Default::No });
    }
    // El orden de una tabla hash cambia de una vez a otra.
    std::sort(result.begin(), result.end(), [](const Viewer &a, const Viewer &b) { return a.id < b.id; });
    return result;
}

std::optional<Command> DesktopEntries::command(const QString &id, const QString &path) const
{
    const auto it = entries_.constFind(id);
    if (it == entries_.cend())
        return std::nullopt;
    QStringList exec = it->exec;
    // También puede ir dentro de otra cosa: «--file=%f».
    static const QRegularExpression code(QStringLiteral("(?<!%)(?:%%)*%[fFuU]"));
    if (std::none_of(exec.cbegin(), exec.cend(), [](const QString &argument) { return code.match(argument).hasMatch(); }))
        exec << QStringLiteral("%f");

    Command command;
    command.program = exec.takeFirst();
    for (const QString &argument : std::as_const(exec)) {
        if (isFileCode(argument)) {
            const QString option = readOnlyOption(it->program);
            if (!option.isEmpty()) {
                // Flatpak pone entre «@@» los ficheros que deja ver al programa: ahí no va una opción.
                const bool forwarded = !command.arguments.isEmpty()
                    && command.arguments.last().startsWith(QLatin1String("@@"));
                command.arguments.insert(command.arguments.size() - (forwarded ? 1 : 0), option);
            }
            command.arguments << (argument.compare(QLatin1String("%u"), Qt::CaseInsensitive) == 0
                    ? QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded)
                    : path);
        } else if (argument == QLatin1String("%i")) {
            if (!it->icon.isEmpty())
                command.arguments << QStringLiteral("--icon") << it->icon;
        } else {
            QString out;
            for (qsizetype i = 0; i < argument.size(); ++i) {
                if (argument[i] != QLatin1Char('%') || i + 1 == argument.size()) {
                    out += argument[i];
                    continue;
                }
                const QChar letter = argument[++i];
                if (letter == QLatin1Char('%'))
                    out += letter;
                else if (letter == QLatin1Char('c'))
                    out += it->name;
                else if (letter == QLatin1Char('k'))
                    out += it->file;
                else if (letter.toLower() == QLatin1Char('f'))
                    out += path;
                else if (letter.toLower() == QLatin1Char('u'))
                    out += QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded);
                // Los demás están retirados, y se quitan.
            }
            if (!out.isEmpty() || argument.isEmpty())
                command.arguments << out;
        }
    }
    return command;
}

} // namespace libros
