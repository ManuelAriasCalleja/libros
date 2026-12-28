// Correcciones del usuario sobre los metadatos (M-3 a M-6). Todo vive en el catálogo y todo se puede
// deshacer (I-7). Los ficheros no se tocan, menos los que el usuario quita: repetidos o con algún problema
// (`Discard`).
#pragma once

#include "libros/AuthorNames.hpp"
#include "libros/Metadata.hpp"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace libros {

// Lo que se cambia en uno o en varios libros: solo los campos que tienen valor. Un valor vacío
// borra el dato, que no es lo mismo que no tocarlo.
struct BookEdit {
    std::optional<QString> title;
    std::optional<QStringList> authors; // solo los autores; traductores e ilustradores se conservan
    std::optional<QString> series;
    std::optional<std::optional<double>> seriesIndex;
    std::optional<QString> description;
    std::optional<QString> language;
    std::optional<QString> publisher;
    std::optional<QString> date;
    std::optional<QString> isbn;
    std::optional<QStringList> tags; // las que deben quedar
    QStringList addTags;             // para varios libros: añadir y quitar sin tocar las demás
    QStringList removeTags;

    bool isEmpty() const
    {
        return !title && !authors && !series && !seriesIndex && !description && !language && !publisher && !date
            && !isbn && !tags && addTags.isEmpty() && removeTags.isEmpty();
    }
};

enum class ChangeType {
    Edit,
    Confirm,
    Reset,
    Group,
    Split,
    Reject,
    MergeAuthors,
    RenameAuthor,
    SaveSearch,
    DeleteSearch,
    Discard, // ficheros repetidos
    DiscardFaulty, // ficheros con algún problema
};

inline bool removesFiles(ChangeType type) { return type == ChangeType::Discard || type == ChangeType::DiscardFaulty; }

// Una operación que se puede deshacer.
struct Change {
    qint64 id = 0;
    ChangeType type = ChangeType::Edit;
    int count = 0;  // a cuántos libros, grupos, autores o ficheros afectó
    QString name;   // el título o el nombre, si era uno solo
    qint64 work = 0; // el libro, si era uno solo
    int lost = 0;   // de los ficheros quitados, cuántos no están en la papelera y no pueden volver
};

// Por qué dos libros parecen el mismo.
enum class DuplicateReason { Identical, SameTitle, SameIsbn };

// Un grupo de libros que parecen el mismo (M-6).
struct DuplicateGroup {
    DuplicateReason reason = DuplicateReason::SameTitle;
    QList<qint64> workIds;
    QString title; // el del primero, para la lista
    // Se puede agrupar sin mirarlo: mismo contenido, o mismo título y autor. Los que solo
    // coinciden en el ISBN no, porque hay ISBN mal puestos.
    bool safe = true;
};

// Un fichero de un libro repetido, con lo que hace falta para decidir si sobra.
// Cómo era un fichero cuando se vio, para no confundirlo con otro que esté después en su sitio.
struct FileStamp {
    qint64 size = -1; // -1: no se sabe, y entonces no es ninguno
    qint64 mtimeMs = 0;
    std::optional<quint64> quickHash;
    bool operator==(const FileStamp &) const = default;
};

struct RepeatedFile {
    qint64 id = 0;
    qint64 collection = 0;
    QString path; // empezando por el nombre de la colección
    QString format;
    qint64 size = 0;
    std::optional<quint64> hash; // la completa; solo la tienen los que pueden ser idénticos a otro
    QString language;
    std::optional<double> position; // en la serie
    bool cover = false;
    bool external = false;    // lo gestiona otro programa (Calibre)
    bool principal = false;   // de él salen los datos del libro
    bool recoverable = true;  // donde está hay papelera
    bool converted = false;   // lo ha hecho el programa a partir de otro
    FileStamp stamp;
};

struct RepeatedBook {
    QString title;
    QList<RepeatedFile> files;
};

// Por qué sobra un fichero: hay otro idéntico, otro mejor en el mismo formato, u otro en un formato mejor; o tiene
// algún problema, y entonces no se queda ninguno en su lugar.
enum class DiscardReason { Identical, SameFormat, OtherFormat, Faulty };

// Un fichero que sobra, y el que se queda en su lugar.
struct Discard {
    qint64 file = 0;
    qint64 keeper = 0;
    DiscardReason reason = DiscardReason::Identical;
    bool permanent = false; // no hay papelera, y el usuario sabe que se borra del todo
    std::optional<IssueType> issue = std::nullopt; // con `Faulty`, lo que el usuario ha visto que le pasa
    // Cómo eran los dos en la lista. Un escaneo de después puede haber puesto otro libro en el mismo número.
    FileStamp seen = {};
    FileStamp keeperSeen = {};
};

// Uno que ya se ha quitado.
struct Discarded {
    Discard discard;
    QString trashed; // dónde ha quedado en la papelera; vacío si no está en ella
};

// Uno que se quitó, para devolverlo a su sitio.
struct DiscardedFile {
    qint64 file = 0;
    QString trashed;
    QString trashedFromRoot; // lo mismo desde la carpeta de la colección, por si el disco está ahora en otro sitio
    QString root;
    QString path; // absoluta
    qint64 size = 0;
    std::optional<quint64> quickHash;
};

struct AuthorInfo {
    qint64 id = 0;
    QString name;
    QString sort;
    qint64 books = 0;
};

// Grupos de autores que podrían ser la misma persona: las mismas palabras en otro orden, un
// nombre con iniciales, o una letra cambiada. Son sugerencias: decide el usuario (M-5).
QList<QList<qint64>> similarAuthors(const QList<AuthorInfo> &authors);

} // namespace libros
