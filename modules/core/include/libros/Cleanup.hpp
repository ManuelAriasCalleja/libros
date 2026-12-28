// Quitar lo que sobra de los libros repetidos, y los ficheros con algún problema. Es lo único del programa que quita
// ficheros de una colección, y solo los que el usuario ha visto en una lista y ha confirmado (E-6, E-8, I-6).
#pragma once

#include "libros/Edit.hpp"
#include "libros/FormatReader.hpp"
#include "libros/Store.hpp"
#include "libros/Trash.hpp"

#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <optional>

namespace libros {

// Con cuál quedarse de varios del mismo formato. Si en lo primero empatan, decide lo segundo.
enum class KeepFirst { WithCover, Largest };

// Qué sobra. Cada regla se puede quitar.
struct CleanupRules {
    bool identical = true; // de los idénticos, queda uno
    std::optional<KeepFirst> sameFormat; // de los del mismo formato, el mejor
    QStringList formats; // estos, si el libro está también en otro que no sea de estos
    bool external = false; // también los que gestiona Calibre, que no se entera
};

// Los libros con más de un fichero, y los que parecen el mismo sin duda; o, si se dan grupos, solo esos. Dice de
// cada fichero si donde está hay papelera.
QList<RepeatedBook> repeatedBooks(Store &store, Trash &trash, const QList<QList<qint64>> &groups = {});

// Los ficheros que no se han podido leer bien. Dice de cada uno si donde está hay papelera.
QList<Issue> listIssues(Store &store, Trash &trash);

// Lo que sobra de un libro. No toca nada. Siempre queda al menos un fichero, y el que se da como `keeper` es de
// los que quedan. Los de otro idioma, o de otro número de la serie, no son el mismo libro.
QList<Discard> planCleanup(const RepeatedBook &book, const CleanupRules &rules);

struct CleanupProgress {
    int done = 0;
    int total = 0;
    QString name; // el fichero que se está mirando
};

// Uno que no se ha quitado, y por qué.
struct KeptFile {
    enum class Reason {
        Changed, // no está, o no es como cuando se vio en la lista
        Recovered, // ya no le pasa lo que el usuario vio en la lista
        KeeperChanged, // el que se iba a quedar en su lugar no está, ha cambiado o no se lee bien
        Different, // no se ha podido comprobar que sean idénticos
        SameFile, // son el mismo fichero, visto por dos sitios
        Companions, // hay otros ficheros que van con él
        NoTrash, // no hay papelera, y no se había avisado de que se borraría del todo
        Failed, // no deja quitarlo
    };
    QString name;
    Reason reason = Reason::Changed;
};

struct CleanupSummary {
    enum class Stop {
        None,
        Cancelled,
        Unknown, // el sistema no ha dicho dónde ha dejado el último
        Failed,
    };
    Stop stop = Stop::None;
    int trashed = 0;
    int deleted = 0; // del todo
    QList<KeptFile> kept;
    QString message; // con `Failed`, por qué
};

// Antes de quitar cada uno se comprueba que sigue siendo como se vio en la lista, y que el que se queda está y se puede
// leer; y si eran idénticos, se comparan enteros. Los que tienen algún problema se vuelven a leer, por si ya no lo
// tienen. Lo quitado es una sola operación del historial. `redo`: lo que se está rehaciendo, si es el caso.
CleanupSummary cleanUp(Store &store, Trash &trash, const ReaderRegistry &readers, const QList<Discard> &discards,
    const std::atomic<bool> *cancel = nullptr, const std::function<void(const CleanupProgress &)> &progress = {},
    qint64 redo = 0);

// Deshace una limpieza: devuelve a su sitio lo que siga en la papelera. `lost`, los que no. Si la carpeta de los
// libros no está accesible, lanza un error y no cambia nada.
std::optional<Change> undoCleanup(Store &store, Trash &trash, qint64 changeId, int &lost);

// Apunta en el historial lo que quitó una limpieza que no llegó a acabar porque el programa murió. Con el candado de los
// escaneos puesto. Devuelve cuántos ficheros.
int finishInterruptedCleanup(Store &store);

} // namespace libros
