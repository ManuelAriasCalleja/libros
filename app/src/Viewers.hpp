// Con qué se abre cada tipo de libro (I-4). Aquí solo se decide; los programas instalados los
// encuentran `DesktopEntries` en Linux y `WindowsHandlers` en Windows.
//
// No basta con el programa que tenga puesto el sistema: si nadie lo ha elegido, es el primero de
// una lista, y puede ser un editor. Con Calibre instalado, los epub se abren con su editor.
#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace libros {

// Un programa instalado que dice abrir un formato.
struct Viewer {
    // Quién ha dicho que sea el programa de ese formato: el usuario, en su escritorio; la
    // distribución; o nadie.
    enum class Default { No, Distribution, User };

    QString id;             // con lo que se recuerda: su lanzador en Linux, su .exe en Windows
    QString name;           // como lo llama el menú del sistema
    QString program;        // ver `programName`
    QStringList categories; // las del lanzador; en Windows no hay
    Default systemDefault = Default::No;
};

// Los que sirven para leer, del más adecuado al menos y sin repetir. Los que cambiarían el libro
// (editores) o harían otra cosa con él (gestores de bibliotecas) solo salen si no hay más.
QList<Viewer> rankViewers(const QString &format, const QList<Viewer> &found);

// El elegido, si sigue instalado; si no, el primero. `nullptr` si no hay ninguno.
const Viewer *chooseViewer(const QList<Viewer> &ranked, const QString &chosen);

// Los tipos MIME con los que los programas de Linux declaran un formato, el principal primero.
QStringList mimeTypes(const QString &format);

// Lo abre, aunque no lo declare.
bool opensUndeclared(const QString &program, const QString &format);

// La opción que hace que el programa no escriba nada en la carpeta del libro; vacía si no la necesita.
QString readOnlyOption(const QString &program);

// «/usr/bin/Okular» y «C:\…\Okular.exe» → «okular»
QString programName(const QString &path);

} // namespace libros
