// Los programas instalados en un escritorio de Linux, por sus lanzadores: los ficheros .desktop y
// los mimeapps.list de freedesktop.org. Solo se leen.
#pragma once

#include "Viewers.hpp"

#include <QHash>

#include <optional>

namespace libros {

struct Command {
    QString program;
    QStringList arguments;
};

class DesktopEntries {
public:
    // Dónde se buscan, lo que más manda primero.
    struct Places {
        QStringList userLists;   // los mimeapps.list del usuario
        QStringList systemLists; // los de la distribución
        QStringList folders;     // las carpetas «applications»
        QString locale;          // «es_ES»
    };
    static Places systemPlaces();

    // Lee todos los lanzadores: son unos cientos de ficheros pequeños.
    explicit DesktopEntries(const Places &places);

    // Los que abren ese formato, sin ordenar.
    QList<Viewer> viewers(const QString &format) const;
    // La orden que abre el libro con ese lanzador.
    std::optional<Command> command(const QString &id, const QString &path) const;

private:
    struct Entry {
        QString file;
        QString name;
        QString icon;
        QStringList exec;
        QString program;
        QStringList categories;
        QStringList mimeTypes;
    };
    using Associations = QHash<QString, QStringList>; // de tipo MIME a lanzadores

    static std::optional<Entry> readEntry(const QString &file, const QString &locale);
    void readList(const QString &file, Associations &defaults, bool user);

    QHash<QString, Entry> entries_;
    Associations userDefaults_;
    Associations systemDefaults_;
    Associations added_;
    Associations removed_;
};

// La orden de un lanzador (`Exec`), en trozos y sin comillas; los códigos como %U se quedan.
// Vacía si está mal escrita.
QStringList splitExec(const QString &exec);

} // namespace libros
