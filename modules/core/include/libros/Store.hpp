// El almacén: el único componente que ejecuta SQL. Cada hilo abre el suyo sobre el mismo
// catálogo (SQLite en modo WAL: un escritor y todos los lectores que haga falta).
#pragma once

#include "libros/AuthorNames.hpp"
#include "libros/Edit.hpp"
#include "libros/Metadata.hpp"
#include "libros/Migrations.hpp"

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QVariant>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class QJsonObject;
class QJsonValue;
class QSqlQuery;

namespace libros {

class WorkSet;
struct SearchCache;

struct Collection {
    qint64 id = 0;
    QString name;
    QString root;
    bool available = true;
    bool fullText = true;
    QString lastScan; // vacío si no se ha escaneado nunca
    bool converted = false; // la de los libros convertidos: la única en la que el programa guarda algo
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
    bool incomplete = false; // parte de lo que se sabe del libro ha salido del nombre del fichero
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
    // Faltaban en las fuentes, y lo que haya se ha deducido del nombre del fichero.
    bool missingTitle = false;
    bool missingAuthor = false;
    bool incomplete() const { return missingTitle || missingAuthor; }
};

struct Issue {
    qint64 collectionId = 0;
    std::optional<qint64> fileId;
    QString path;
    IssueType type = IssueType::Corrupt;
    QString details;
    QString date;
    // Para quitar el fichero, si el usuario quiere.
    qint64 size = 0;
    bool external = false;    // lo gestiona otro programa (Calibre)
    bool removable = false;   // el problema es del libro, y el fichero está a mano
    bool recoverable = true;  // donde está hay papelera; lo dice `Cleanup`
    FileStamp stamp;
};

// Dónde está un fichero y de dónde sale su portada.
struct FileLocation {
    qint64 fileId = 0;
    QString path; // absoluta
    QString format;
    QString coverPath;      // dentro del fichero; vacía si no lleva
    quint64 coverKey = 0;   // cambia cuando puede haber cambiado la portada; 0 si no se sabe
    bool external = false;  // otro programa (Calibre) sabe algo de él
    bool available = true;  // su colección está accesible
    QString collection;
};

// Un fichero de un libro, para copiarlo.
struct WorkFile {
    QString path; // absoluta
    QString format;
    bool readable = true; // falso si tiene algún problema
};

// Un libro y el EPUB que se ha sacado de él.
struct ConvertedCopy {
    qint64 workId = 0; // el original
    QString file; // absoluta
    bool known = true; // está apuntado que es suyo; si no, solo se sabe por el nombre
};

struct FileView {
    qint64 id = 0;
    QString collection;
    QString path;
    QString format;
    qint64 size = 0;
    QString state;
};

struct NamedRef {
    qint64 id = 0;
    QString name;
};

struct BookView {
    qint64 workId = 0;
    QString title;
    QStringList authors;         // con su papel, si no es autor
    QList<NamedRef> people;      // los mismos, para buscar por ellos
    std::optional<qint64> seriesId;
    QList<NamedRef> tagRefs;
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
    QStringList corrected;       // campos que ha corregido el usuario
    QList<qint64> duplicates;    // otros libros que parecen el mismo
    FileLocation cover; // el fichero del que se enseña la portada
    QList<FileView> files;
};

// Para recorrer muchos, sin lo que cuesta: `DataOnly`, sin portada, repetidos ni lo corregido;
// `Edit`, con lo corregido.
enum class BookDetail { Full, Edit, DataOnly };

struct SearchRow {
    qint64 workId = 0;
    QString title;
    QString authors;
    QString series;
    std::optional<double> seriesIndex;
    QString formats;
    QString location; // la carpeta, empezando por la colección
    int copies = 0;   // en cuántos ficheros está
    FileLocation file; // el primero, que es del que se enseña la portada
};

enum class SortOrder { Title, Author, Series, Published, Added };

// Libros que piden atención (B-7).
enum class Maintenance {
    None,
    Incomplete,
    NoCover,
    NoAuthor,
    NoLanguage,
    ExactDuplicates,
    ProbableDuplicates,
    Corrected,
    Grouped,
};

// Una búsqueda con nombre (B-8).
struct SavedSearch {
    qint64 id = 0;
    QString name;
    QString data; // JSON; lo escribe y lo lee quien la guarda
};

// Lo que acota una búsqueda (B-3). Vacío no acota nada.
struct SearchFilter {
    std::optional<qint64> collectionId;
    QString folder; // carpeta de primer nivel de la colección
    QString format;
    QString language;
    std::optional<qint64> authorId;
    std::optional<qint64> seriesId;
    std::optional<qint64> tagId;
    int yearFrom = 0;
    int yearTo = 0;
    Maintenance maintenance = Maintenance::None;

    bool isEmpty() const
    {
        return !collectionId && folder.isEmpty() && format.isEmpty() && language.isEmpty() && !authorId && !seriesId
            && !tagId && !yearFrom && !yearTo && maintenance == Maintenance::None;
    }
};

// Los valores entre los que se puede elegir en el panel de filtros, con cuántos libros hay.
struct Facet {
    qint64 id = 0;
    QString name;
    qint64 count = 0;
};

struct CollectionFacet {
    Collection collection;
    qint64 count = 0;
    QList<Facet> folders; // las de primer nivel
};

struct Facets {
    QList<CollectionFacet> collections;
    QList<Facet> formats;
    QList<Facet> languages;
    QList<Facet> tags;
    qint64 books = 0;
    qint64 issues = 0;
};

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

    // Donde está el catálogo si no se dice otra cosa.
    static QString defaultPath();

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

    // Mientras dure, todas las lecturas son de la misma foto del catálogo, aunque otro hilo lo cambie. Se
    // pueden anidar, y dentro de una transacción no hacen nada.
    class Snapshot {
    public:
        explicit Snapshot(Store &store);
        ~Snapshot();
        Snapshot(const Snapshot &) = delete;
        Snapshot &operator=(const Snapshot &) = delete;

    private:
        Store &store_;
        bool own_;
    };

    // Colecciones. Añadir o mover una que se solape con otra, o que contenga el catálogo,
    // es un error: una carpeta no puede estar en dos colecciones.
    Collection addCollection(const QString &name, const QString &root);
    // La de los libros convertidos que hay en esa carpeta; si todavía no lo es, la añade.
    Collection convertedCollection(const QString &root);
    // ¿Podría ser una colección? No, si se solapa con otra o tiene dentro el catálogo. Puede no existir todavía.
    bool isFreeRoot(const QString &real);
    QList<Collection> collections();
    std::optional<Collection> collection(qint64 id);
    void setCollectionRoot(qint64 id, const QString &root);
    void setCollectionAvailable(qint64 id, bool available);
    void markCollectionScanned(qint64 id, const QDateTime &when);
    void removeCollection(qint64 id);

    // Para el escáner.
    QList<KnownFile> knownFiles(qint64 collectionId);
    // Los que tienen esa huella en las demás colecciones.
    // Para que no escaneen dos programas a la vez, ni se quite una colección mientras se escanea.
    QString scanLockPath() const;
    // Borra un fichero que se dio de alta por no saber que era un libro que ya estaba, si el usuario no
    // ha hecho nada con él. Falso si tiene algo que guardar, y entonces no se toca.
    bool discardUntouched(qint64 fileId);
    QList<KnownFile> filesByQuickHash(quint64 quickHash, qint64 size, qint64 notInCollection);
    std::optional<KnownFile> knownFile(qint64 fileId);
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
    std::optional<IssueType> fileIssue(qint64 fileId);

    // Para los clientes.
    // Las obras que cumplen, en orden. Después se piden los datos de las que hagan falta.
    QList<qint64> searchIds(const QString &match, SortOrder order, const SearchFilter &filter = {});
    QList<SearchRow> rows(const QList<qint64> &workIds);
    // Con qué número y qué nombre está ahora: puede haberse unido a otro, o haber cambiado de nombre.
    NamedRef currentAuthor(const NamedRef &author);
    Facets facets();
    std::optional<FileLocation> fileLocation(qint64 fileId);
    // Sin los desaparecidos.
    QList<WorkFile> workFiles(qint64 workId);
    // Los autores como en `SearchRow::authors`, pero como se ordenan: «Ferrán, Julio & Nadal, Eva».
    QString authorSort(qint64 workId);
    qint64 countMatches(const QString &match);
    std::optional<BookView> book(qint64 workId, BookDetail detail = BookDetail::Full);
    QList<QList<FileView>> exactDuplicates();
    CatalogTotals totals();

    // Correcciones (M-4). Cada una es una operación del historial; devuelven cuántos libros
    // han cambiado, y no apuntan nada si no cambia ninguno.
    int editBooks(const QList<qint64> &workIds, const BookEdit &edit);
    // Da por buenos el título y el autor deducidos.
    int confirmBooks(const QList<qint64> &workIds);
    // Vuelve a lo que dicen el fichero y Calibre.
    int resetBooks(const QList<qint64> &workIds);

    // Agrupación (M-6).
    QList<DuplicateGroup> duplicateGroups();
    // De cada grupo quedan los datos del mejor descrito; o, con `keepFirst`, los del primero, salvo que lo corregido
    // esté en otro.
    int groupWorks(const QList<QList<qint64>> &groups, bool keepFirst = false);
    // Los grupos que juntan cada original con su copia, para lo anterior. Sin las que no están en el catálogo, las que ya
    // son parte de otro libro y las que el usuario ha dicho que no son el mismo.
    QList<QList<qint64>> joinableCopies(const QList<ConvertedCopy> &copies);
    bool isCatalogued(const QString &file);
    // De quién es cada convertido: el nombre no lo dice, que dos libros pueden llamarse igual. `file` es su ruta, y
    // `source` la del original.
    void addConversion(const QString &file, const QString &source);
    // Los nombres (`pathKey`) de los que hay apuntados en la carpeta; con `workId`, solo los de ese libro.
    QStringList conversions(const QString &folder, qint64 workId = 0);
    // El libro al que iría a parar un fichero que apareciera ahí, porque ya hubo uno; 0 si a ninguno.
    qint64 workAt(const QString &path);
    // ¿Podría ser de otro libro el convertido que hay ahí, del que no hay nada apuntado?
    bool mayBelongToAnother(const QString &file, qint64 workId);
    bool hasFiles(qint64 collectionId); // sin los desaparecidos
    int splitWork(qint64 workId);
    int rejectGroups(const QList<QList<qint64>> &groups);

    // Quitar ficheros: véase `Cleanup`, que es quien los toca. Aquí solo se apunta.
    // Los libros con más de un fichero y los que parecen el mismo sin duda; o, si se dan grupos, solo esos.
    // Únicamente cuentan los ficheros que están y se leyeron sin ningún problema.
    QList<RepeatedBook> repeatedBooks(const QList<QList<qint64>> &groups = {});
    // Da por desaparecidos los ficheros que ya se han quitado, y junta su libro con el del que se queda, si lo hay,
    // para que no se pierda lo corregido. Los de una vez son todos repetidos, o todos con algún problema. Devuelve
    // cuántos.
    int discardFiles(const QList<Discarded> &files);
    // Los que se quitaron en una operación del historial, y los que hay que volver a quitar para rehacer otra.
    QList<DiscardedFile> discardedIn(qint64 changeId);
    // Mientras se quitan, uno a uno: si el programa muere a mitad, se sabe qué se quitó y dónde está. Lo olvidan
    // `discardFiles`, al apuntarlos todos, y `forgetPending`.
    void addPending(const Discarded &file);
    QList<Discarded> pendingDiscards();
    void forgetPending(const QList<qint64> &files);
    QList<Discard> discardsToRedo(qint64 undoneId);

    // Autores (M-5).
    QList<AuthorInfo> authors();
    // Dicen si ha cambiado algo. Al unirlos se les puede poner otro nombre, y es una sola operación.
    bool mergeAuthors(qint64 into, const QList<qint64> &others, const QString &newName = {});
    bool renameAuthor(qint64 id, const QString &name);

    // Deshacer (I-7), de lo último a lo primero.
    std::optional<Change> lastChange();
    // Con `id`, solo si la última sigue siendo esa. `restored`: si lo que se deshace es haber quitado
    // ficheros, los que han vuelto a su sitio.
    std::optional<Change> undo(qint64 id = 0, const QSet<qint64> &restored = {});
    // Lo mismo, de una limpieza: `bringBack` devuelve los ficheros a su sitio y dice cuáles, sin que entretanto pueda
    // apuntarse otra cosa. Si lo último no es esa, no se le llama.
    std::optional<Change> undoDiscard(qint64 id, const std::function<QSet<qint64>()> &bringBack);
    // Rehacer lo deshecho, hasta que se haga otra cosa. Nada, si ya no hay nada que cambiar. `discarded`: si
    // es quitar ficheros, los que se han vuelto a quitar.
    std::optional<Change> lastUndone();
    std::optional<Change> redo(qint64 id = 0, const QList<Discarded> &discarded = {});

    QList<SavedSearch> savedSearches();
    // Los números de una búsqueda guardada, al día: lo que ya no está puede haber dejado el suyo a otro. Si
    // falta algo de lo que buscaba, `missing` dice qué.
    QJsonObject resolveSearch(const QJsonObject &data, QString &missing);
    bool saveSearch(const QString &name, const QString &data);
    bool deleteSearch(qint64 id);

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
    int checkCatalog(int target);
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

    // Tiene ficheros. Una obra que se ha agrupado en otra se queda vacía y no se puede corregir.
    bool isLive(qint64 workId);
    qint64 primaryFile(qint64 workId);
    qint64 primaryEdition(qint64 workId);
    BookMetadata extracted(qint64 fileId, const QString &source);
    std::optional<ResolvedBook> resolveStored(qint64 workId);
    QString sourceSignature(qint64 workId);
    QJsonValue readField(qint64 workId, const QString &field);
    void writeField(qint64 workId, const QString &field, const QJsonValue &value);
    bool isFieldCorrected(qint64 workId, const QString &field);
    void setFieldCorrected(qint64 workId, const QString &field, bool corrected);
    QJsonValue resolvedField(const ResolvedBook &book, const QString &field);
    QJsonObject snapshot(qint64 workId, const QStringList &fields);
    void restore(const QJsonObject &snapshot);
    void updateIncomplete(qint64 workId, bool incomplete);
    QJsonArray signatures(const QList<qint64> &works);
    QJsonArray authorSignatures(const QList<qint64> &authors);
    void refreshFromSources(qint64 workId, const QStringList &fields);
    static const QStringList &workFields();
    QJsonArray respellName(const QString &table, qint64 id, const QString &name, const QString &sort);
    void respellBack(const QJsonArray &before);
    QJsonObject changeAuthorName(qint64 id, const QString &name);
    // Las obras de las que vienen sus ediciones, ella incluida: lo que se dijo de ellas vale para ella.
    QList<qint64> identitiesOf(qint64 workId);
    bool areDistinct(qint64 a, qint64 b);
    qint64 markDistinct(const QList<qint64> &works, QJsonArray &pairs);
    // Junta las obras de cada grupo en una. Devuelve lo que hace falta para separarlas, y el título de la última.
    QJsonArray joinWorks(const QList<QList<qint64>> &groups, QString &name, bool keepFirst = false);
    void afterLosingEditions(qint64 workId);
    void updateSorts(qint64 workId);
    void refreshAuthorSorts();
    void refreshTitleSorts();
    void updateAuthorSort(qint64 workId);
    void reindexAuthorWorks(qint64 authorId);
    // `request`: lo que se pidió, para poder rehacerlo.
    void addHistory(ChangeType type, int count, const QString &name, qint64 work, const QJsonObject &data, const QJsonObject &request);
    std::optional<Change> topOf(const QString &table);
    void clearHistory();
    QString workTitle(qint64 workId);

    // Para buscar, siempre dentro de una `Snapshot`.
    SearchCache &searchCache();
    const std::vector<qint64> &worksInOrder(SortOrder order);
    // Las obras que da la consulta, que tiene que ser sencilla: una columna, sin ordenar, por un índice o
    // recorriendo una tabla.
    std::shared_ptr<const WorkSet> worksWhere(const QString &sql, const QVariantList &values = {});
    std::shared_ptr<const WorkSet> rememberedSet(const QString &key, const std::function<void(WorkSet &)> &fill);
    std::shared_ptr<const WorkSet> hiddenWorks();
    std::shared_ptr<const WorkSet> worksWithIdenticalFile();
    std::shared_ptr<const WorkSet> probableDuplicates();

    QList<qint64> likelyDuplicatesOf(qint64 workId);
    std::optional<KnownFile> fileAt(const QString &path);
    KnownFile knownFileFrom(QSqlQuery &query);
    static FileLocation locationFrom(const QSqlQuery &query, int first);

    QString path_;
    QString connectionName_;
    std::unordered_map<std::string, std::unique_ptr<QSqlQuery>> statements_;
    qint64 redoing_ = 0; // lo que se está rehaciendo
    QList<qint64> redoWorks_; // los números que tienen que volver a tener los libros que cree
    std::unique_ptr<SearchCache> searchCache_;
    bool inTransaction_ = false;
    qint64 rollbacks_ = 0;
};

} // namespace libros
