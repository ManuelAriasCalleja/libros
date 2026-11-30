// El almacén: el único componente que ejecuta SQL. Cada hilo abre el suyo sobre el mismo
// catálogo (SQLite en modo WAL: un escritor y todos los lectores que haga falta).
#pragma once

#include "libros/AuthorNames.hpp"
#include "libros/Metadata.hpp"
#include "libros/Migrations.hpp"

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>
#include <QVariant>

#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>

class QSqlQuery;

namespace libros {

struct Collection {
    qint64 id = 0;
    QString name;
    QString root;
    bool available = true;
    bool fullText = true;
    QString lastScan; // vacío si no se ha escaneado nunca
};

struct KnownFile {
    qint64 id = 0;
    qint64 collectionId = 0;
    QString path;
    QString pathKey;
    QString format;
    qint64 size = 0;
    qint64 mtimeMs = 0;
    std::optional<quint64> quickHash;
    QString state; // «presente», «desaparecido», «ilegible»
    bool accessible = true;
    bool retry = false;
    int readerVersion = 0;
    quint64 externalSignature = 0;
};

// Datos del fichero, aparte de los del libro que contiene.
struct FileData {
    QString path;
    QString format;
    qint64 size = 0;
    qint64 mtimeMs = 0;
    std::optional<quint64> quickHash;
    int readerVersion = 0;
    bool unreadable = false;
    bool retry = false;
    quint64 externalSignature = 0;
};

// Metadatos ya completados (M-2) y listos para guardar.
struct ResolvedBook {
    BookMetadata extracted;               // lo que dijo el fichero
    std::optional<BookMetadata> external; // lo que dijo otro programa
    QString externalSource;               // cuál: «calibre»
    BookMetadata current;                 // lo que vale, de los dos
    QString title;
    QList<std::pair<AuthorName, Role>> people;
    QString series;
    std::optional<double> seriesIndex;
    bool incomplete = false;
};

struct Issue {
    qint64 collectionId = 0;
    std::optional<qint64> fileId;
    QString path;
    IssueType type = IssueType::Corrupt;
    QString details;
    QString date;
};

struct FileView {
    qint64 id = 0;
    QString collection;
    QString path;
    QString format;
    qint64 size = 0;
    QString state;
};

struct BookView {
    qint64 workId = 0;
    QString title;
    QStringList authors;
    QString series;
    std::optional<double> seriesIndex;
    QString language;
    QString publisher;
    QString date;
    QString isbn;
    QString description;
    QStringList tags;
    std::optional<int> rating;
    QStringList contents;
    bool incomplete = false;
    QList<FileView> files;
};

struct SearchRow {
    qint64 workId = 0;
    QString title;
    QString authors;
    QString series;
    std::optional<double> seriesIndex;
    QString formats;
    QString location; // la carpeta, empezando por la colección
    int copies = 0;   // en cuántos ficheros está
};

enum class SortOrder { Title, Author, Series, Published, Added };

struct CatalogTotals {
    qint64 works = 0;
    qint64 files = 0;
    qint64 missing = 0;
    qint64 incomplete = 0;
    qint64 authors = 0;
    qint64 issues = 0;
    qint64 duplicateFiles = 0;
};

class Store {
public:
    // Abre el catálogo, o lo crea, y lo pone al día. Antes de migrar uno que ya tiene datos
    // guarda una copia al lado.
    static std::unique_ptr<Store> open(
        const QString &path, const QList<Migration> &migrations = builtInMigrations());
    ~Store();
    Store(const Store &) = delete;
    Store &operator=(const Store &) = delete;

    QString path() const { return path_; }

    // Deshace lo hecho si no se llega a `commit`.
    class Transaction {
    public:
        explicit Transaction(Store &store);
        ~Transaction();
        Transaction(const Transaction &) = delete;
        Transaction &operator=(const Transaction &) = delete;
        void commit();

    private:
        Store &store_;
        bool open_ = true;
    };

    // Colecciones. Añadir o mover una que se solape con otra, o que contenga el catálogo,
    // es un error: una carpeta no puede estar en dos colecciones.
    Collection addCollection(const QString &name, const QString &root);
    QList<Collection> collections();
    std::optional<Collection> collection(qint64 id);
    void setCollectionRoot(qint64 id, const QString &root);
    void setCollectionAvailable(qint64 id, bool available);
    void markCollectionScanned(qint64 id, const QDateTime &when);
    void removeCollection(qint64 id);

    // Para el escáner.
    QList<KnownFile> knownFiles(qint64 collectionId);
    QList<KnownFile> filesByQuickHash(quint64 quickHash, qint64 size);
    qint64 insertBook(qint64 collectionId, const FileData &file, const ResolvedBook &book);
    void updateBook(qint64 fileId, const FileData &file, const ResolvedBook &book);
    // El contenido es el mismo y solo ha cambiado dónde está o su fecha.
    void relocateFile(qint64 fileId, qint64 collectionId, const QString &path, qint64 mtimeMs);
    // El fichero ha dejado de poder leerse: cambia el estado y conserva los metadatos.
    void markUnreadable(qint64 fileId, const FileData &file);
    // Quita al fichero su ruta, para dejarla libre mientras se recolocan varios.
    void detachPath(qint64 fileId);
    void markPresent(qint64 fileId);
    void markMissing(qint64 fileId);
    void setAccessible(qint64 fileId, bool accessible);
    bool isKnownAuthor(const QString &key);

    QList<KnownFile> filesNeedingFullHash(qint64 collectionId);
    void setFullHash(qint64 fileId, quint64 hash);

    void clearFileIssues(qint64 fileId);
    void clearLooseIssues(qint64 collectionId);
    void addIssue(const Issue &issue);
    QList<Issue> issues(std::optional<qint64> collectionId = std::nullopt);

    // Para los clientes.
    QList<SearchRow> search(const QString &match, SortOrder order, int limit, int offset = 0);
    qint64 countMatches(const QString &match);
    std::optional<BookView> book(qint64 workId);
    QList<QList<FileView>> exactDuplicates();
    CatalogTotals totals();

    QStringList integrityProblems();
    void backupTo(const QString &destination);
    int schemaVersion();
    // Solo para pruebas y diagnóstico.
    QVariant scalar(const QString &sql, const QVariantList &values = {});

private:
    explicit Store(const QString &path);

    using RowHandler = std::function<void(QSqlQuery &)>;
    qint64 run(const QString &sql, const QVariantList &values = {}, const RowHandler &row = {});
    QSqlQuery &statement(const QString &sql);
    void configure();
    void migrate(const QList<Migration> &migrations);
    void checkRoot(const QString &root, qint64 exceptId);

    qint64 authorId(const AuthorName &name);
    qint64 seriesId(const QString &name);
    qint64 tagId(const QString &name);
    bool isCorrected(const QString &column, qint64 id, const QString &field);
    void setPeople(qint64 workId, const ResolvedBook &book);
    void setFileTags(qint64 workId, const QStringList &tags);
    void storeExtracted(qint64 fileId, const ResolvedBook &book);
    void storeExtracted(qint64 fileId, const QString &source, const BookMetadata &metadata);
    void indexWork(qint64 workId);
    void removeOrphans();
    KnownFile knownFileFrom(QSqlQuery &query);

    QString path_;
    QString connectionName_;
    std::unordered_map<std::string, std::unique_ptr<QSqlQuery>> statements_;
};

} // namespace libros
