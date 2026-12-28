#include "libros/Scanner.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/Cleanup.hpp"
#include "libros/DirectoryWalker.hpp"
#include "libros/Errors.hpp"
#include "libros/FileNames.hpp"
#include "libros/Hash.hpp"
#include "libros/Resolve.hpp"
#include "libros/Text.hpp"
#include "libros/WatchedFile.hpp"

#include "CatalogFile.hpp"
#include "Folder.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace libros {

namespace {

// Un fichero que hay que leer: nuevo, cambiado, o leído con una versión anterior del lector.
struct Job {
    WalkEntry entry;
    std::optional<KnownFile> known; // el registro que hay que poner al día, si ya existe
    std::optional<quint64> quickHash;
    bool hashTried = false; // sin huella, porque no se puede leer o porque está vacío
    bool moved = false;     // se relee porque ha cambiado de sitio: no cuenta como cambiado
    // El registro que se dio de alta en esta ruta sin haber podido leer el fichero. Ahora se puede: si
    // resulta ser un libro movido, sobra.
    std::optional<KnownFile> placeholder = std::nullopt;
};

struct Processed {
    Job job;
    FileData file;
    BookMetadata metadata;
    std::optional<BookMetadata> external;
    std::optional<IssueType> issue;
    QString issueDetails;
    bool externalFailed = false;
    bool vanished = false; // ya no está: se ha borrado, o ha cambiado de nombre, durante el escaneo
};

// Lo que dicen las fuentes externas de una colección: manda la primera que conozca el libro.
class Externals {
public:
    Externals() = default;
    Externals(const ReaderRegistry &readers, const QString &root, const WalkResult &walk)
    {
        for (const auto &source : readers.sources())
            list_.push_back({ source->id(), source->open(root, walk) });
    }

    quint64 signature(const QString &path) const
    {
        for (const auto &[id, external] : list_) {
            if (const quint64 s = external->signature(path))
                return s;
        }
        return 0;
    }

    std::optional<BookMetadata> metadata(const QString &path, bool &failed) const
    {
        for (const auto &[id, external] : list_) {
            if (external->signature(path))
                return external->metadata(path, failed);
        }
        return std::nullopt;
    }

    bool unknown(const QString &path) const
    {
        return std::any_of(list_.cbegin(), list_.cend(), [&](const auto &entry) { return entry.second->unknown(path); });
    }

    // ¿Dicen otra cosa que la última vez? Si no se ha podido mirar, no se sabe.
    bool changed(const KnownFile &file, const QString &path) const
    {
        return !unknown(path) && file.externalSignature != signature(path);
    }

    QString source(const QString &path) const
    {
        for (const auto &[id, external] : list_) {
            if (external->signature(path))
                return id;
        }
        return {};
    }

    QStringList unreadable() const
    {
        QStringList all;
        for (const auto &[id, external] : list_)
            all << external->unreadable();
        return all;
    }

private:
    std::vector<std::pair<QString, std::unique_ptr<ExternalMetadata>>> list_;
};

// El sistema asegura que no existe. Si no deja mirar (permisos, red), no se sabe, y no
// cuenta como que falte.
bool definitelyMissing(const QString &path)
{
    return presenceOf(path) == Presence::Missing;
}

// Abre, saca la huella y lee los metadatos. Se ejecuta en los hilos de lectura: no toca el
// catálogo.
Processed processFile(const QString &root, Job job, const ReaderRegistry &readers, const Externals &externals)
{
    Processed out;
    out.file.path = job.entry.path;
    out.file.size = job.entry.size;
    out.file.mtimeMs = job.entry.mtimeMs;
    const QString extension = extensionOf(job.entry.path);
    const FormatReader *expected = readers.byExtension(extension);
    out.file.format = expected ? expected->format() : extension;
    out.file.readerVersion = expected ? expected->version() : 0;
    out.file.quickHash = job.quickHash;
    // Aparte de si el fichero se puede leer: de uno estropeado, al menos se sabe qué es.
    out.file.externalSignature = externals.signature(job.entry.path);
    out.external = externals.metadata(job.entry.path, out.externalFailed);
    // Que no conste como leído lo que no se ha podido leer: el siguiente escaneo lo verá distinto.
    if (out.externalFailed)
        out.file.externalSignature = 0;

    const auto fail = [&](IssueType type, const QString &details = {}) {
        out.issue = type;
        out.issueDetails = details;
        out.file.unreadable = true;
        out.file.retry = isTransient(type);
    };

    const QString path = root + QLatin1Char('/') + job.entry.path;
    WatchedFile device(path);
    const auto finish = [&] {
        out.job = std::move(job);
        return std::move(out);
    };
    if (!device.open(QIODevice::ReadOnly)) {
        // Qt no siempre dice que es por los permisos.
        const bool permission
            = device.error() == QFileDevice::PermissionsError || (QFileInfo::exists(path) && !QFileInfo(path).isReadable());
        out.vanished = definitelyMissing(path);
        fail(permission ? IssueType::NoPermission : IssueType::ReadError, device.errorString());
        return finish();
    }
    if (device.size() == 0) {
        // Un fichero vacío no tiene nada que lo identifique: dos descargas fallidas no son el mismo libro.
        out.file.quickHash.reset();
        fail(IssueType::Empty);
        return finish();
    }
    // El fichero puede haber crecido desde que se recorrió la carpeta; vale el de ahora.
    out.file.size = device.size();
    if (!out.file.quickHash)
        out.file.quickHash = quickHash(device);
    if (!out.file.quickHash || !device.seek(0)) {
        fail(IssueType::ReadError, device.errorString());
        return finish();
    }

    const QByteArray head = device.read(signatureSize);
    if (device.failed) {
        fail(IssueType::ReadError, device.errorString());
        return finish();
    }
    const FormatReader *reader = readers.find(extension, head);
    if (!reader) {
        fail(IssueType::WrongFormat);
        return finish();
    }
    if (reader != expected)
        out.issue = IssueType::WrongFormat;
    out.file.format = reader->format();
    out.file.readerVersion = reader->version();

    try {
        device.seek(0);
        ReadResult result = reader->read(device);
        out.metadata = std::move(result.metadata);
        // Un .pdf que por dentro es un zip no es un epub estropeado: es otra cosa.
        if (!result.readable)
            fail(reader == expected ? result.issue.value_or(IssueType::Corrupt) : IssueType::WrongFormat,
                result.issueDetails);
        else if (result.issue) {
            out.issue = result.issue;
            out.issueDetails = result.issueDetails;
        }
    } catch (const std::exception &e) {
        // Un fichero estropeado nunca detiene el escaneo (E-8).
        fail(IssueType::Corrupt, QString::fromUtf8(e.what()));
    }
    // Lo que ha fallado es el disco, o la red: se volverá a intentar.
    if (device.failed)
        fail(IssueType::ReadError, device.errorString());
    return finish();
}

// «Título.part1.rar», «Título.part2.rar»...: son un solo libro. Se deja el primer volumen que
// haya, que no siempre es el 1: a veces falta, o es un .exe que se descomprime solo.
// Devuelve, de los que se quitan (por su clave), cuál es el primero.
QHash<QString, QString> keepFirstVolumes(QList<WalkEntry> &files)
{
    static const QRegularExpression re(QStringLiteral("^(.*)\\.part(\\d{1,6})\\.rar$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    QHash<QString, int> first;
    QHash<QString, QString> firstPath;
    for (const WalkEntry &entry : std::as_const(files)) {
        const auto m = re.match(entry.path);
        if (!m.hasMatch())
            continue;
        const QString book = pathKey(m.captured(1));
        const int volume = m.captured(2).toInt();
        if (!first.contains(book) || volume < first.value(book)) {
            first.insert(book, volume);
            firstPath.insert(book, entry.path);
        }
    }
    QHash<QString, QString> removed;
    if (first.isEmpty())
        return removed;
    files.removeIf([&](const WalkEntry &entry) {
        const auto m = re.match(entry.path);
        if (!m.hasMatch())
            return false;
        const QString book = pathKey(m.captured(1));
        if (m.captured(2).toInt() <= first.value(book))
            return false;
        removed.insert(pathKey(entry.path), firstPath.value(book));
        return true;
    });
    return removed;
}

// Reparte trabajos entre hilos y entrega los resultados, en el hilo que llama, por tandas.
// Los hilos no pasan de una cola llena, para no llenar la memoria si el catálogo va lento.
template<typename In, typename Out>
class Pipeline {
public:
    using Work = std::function<Out(In)>;

    Pipeline(const QList<In> &jobs, int threads, Work work, const std::atomic<bool> *cancel)
        : jobs_(jobs.cbegin(), jobs.cend())
        , work_(std::move(work))
        , cancel_(cancel)
    {
        const int n = int(std::min<size_t>(size_t(std::max(1, threads)), std::max<size_t>(1, jobs_.size())));
        running_ = n;
        workers_.reserve(size_t(n));
        for (int i = 0; i < n; ++i)
            workers_.emplace_back([this] { workerLoop(); });
    }

    ~Pipeline()
    {
        {
            const std::lock_guard lock(mutex_);
            stop_ = true;
        }
        space_.notify_all();
        for (std::thread &t : workers_)
            t.join();
    }

    Pipeline(const Pipeline &) = delete;
    Pipeline &operator=(const Pipeline &) = delete;

    // Espera a que haya resultados, hasta `maximum` o hasta que pase medio segundo desde el
    // primero, para que los libros vayan apareciendo aunque el disco sea lento (E-7). Vacío:
    // no queda nada.
    QList<Out> take(int maximum)
    {
        QList<Out> batch;
        std::unique_lock lock(mutex_);
        const auto ready = [this] { return !results_.empty() || running_ == 0; };
        std::chrono::steady_clock::time_point deadline;
        while (batch.size() < maximum) {
            if (batch.isEmpty()) {
                ready_.wait(lock, ready);
                deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            } else if (!ready_.wait_until(lock, deadline, ready)) {
                break;
            }
            if (results_.empty())
                break;
            while (!results_.empty() && batch.size() < maximum) {
                batch.append(std::move(results_.front()));
                results_.pop_front();
            }
            space_.notify_all();
        }
        return batch;
    }

private:
    void workerLoop()
    {
        for (;;) {
            const size_t index = next_.fetch_add(1);
            const bool cancelled = cancel_ && cancel_->load(std::memory_order_relaxed);
            if (index >= jobs_.size() || cancelled)
                break;
            Out result = work_(std::move(jobs_[index]));
            std::unique_lock lock(mutex_);
            space_.wait(lock, [this] { return stop_ || results_.size() < 1000; });
            if (stop_)
                break;
            results_.push_back(std::move(result));
            ready_.notify_one();
        }
        const std::lock_guard lock(mutex_);
        --running_;
        ready_.notify_all();
    }

    std::vector<In> jobs_; // propio: un QList compartido se copiaría desde varios hilos
    Work work_;
    const std::atomic<bool> *cancel_;
    std::atomic<size_t> next_ { 0 };
    std::mutex mutex_;
    std::condition_variable ready_;
    std::condition_variable space_;
    std::deque<Out> results_;
    int running_ = 0;
    bool stop_ = false;
    std::vector<std::thread> workers_;
};

} // namespace

std::optional<IssueType> currentIssue(const QString &root, const QString &path, const ReaderRegistry &readers)
{
    Job job;
    job.entry.path = path;
    return processFile(root, std::move(job), readers, Externals()).issue;
}

class Scanner::Run {
public:
    Run(Scanner &scanner, const Collection &collection, const std::atomic<bool> *cancel,
        const std::function<void(const ScanProgress &)> &progress)
        : store_(scanner.store_)
        , readers_(scanner.readers_)
        , options_(scanner.options_)
        , collection_(collection)
        , cancel_(cancel)
        , progress_(progress)
        , known_([this](const QString &key) { return store_.isKnownAuthor(key); })
    {
        // Leer un epub es sobre todo esperar al disco; más hilos que esto no ayudan, y en
        // un disco mecánico o de red estorban.
        const int cores = int(std::max(1u, std::thread::hardware_concurrency()));
        threads_ = options_.threads > 0 ? options_.threads : std::clamp(cores / 2, 1, 8);
    }

    ScanSummary execute()
    {
        QElapsedTimer timer;
        timer.start();
        scan();
        summary_.cancelled = cancelled();
        summary_.elapsedMs = timer.elapsed();
        return summary_;
    }

private:
    bool cancelled() const { return cancel_ && cancel_->load(std::memory_order_relaxed); }

    void report(ScanProgress::Stage stage, qint64 done, qint64 total) const
    {
        if (progress_)
            progress_({ stage, done, total });
    }

    void scan()
    {
        report(ScanProgress::Stage::Walking, 0, 0);
        root_ = folderIdentity(collection_.root);
        WalkResult walk = walkCollection(
            collection_.root, [this](const QString &name) { return kindOf(name); },
            cancel_, [this](qint64 found) { report(ScanProgress::Stage::Walking, found, 0); });
        if (walk.cancelled)
            return;

        const QList<KnownFile> known = store_.knownFiles(collection_.id);
        const bool hadFiles = std::any_of(known.cbegin(), known.cend(),
            [](const KnownFile &f) { return f.state != QLatin1String("desaparecido"); });
        // Una raíz accesible pero vacía, cuando antes tenía libros, es casi siempre el punto
        // de montaje de un disco que no está conectado (E-9).
        if (!walk.rootAccessible || (walk.entriesSeen == 0 && hadFiles)) {
            notAvailable();
            return;
        }
        store_.setCollectionAvailable(collection_.id, true);
        laterVolumes_ = keepFirstVolumes(walk.files);
        summary_.seen = walk.files.size();
        for (const QString &dir : std::as_const(walk.unreadableDirs)) {
            if (dir.isEmpty())
                rootUnknown_ = true;
            else
                unknownDirs_.insert(pathKey(dir));
        }
        for (const QString &file : std::as_const(walk.unreadableFiles))
            unknownFiles_.insert(pathKey(file));
        externals_ = std::make_unique<Externals>(readers_, collection_.root, walk);

        // Antes de sacar conclusiones de lo que falta o no se puede leer, se mira si la carpeta sigue
        // ahí: si se ha ido el disco, nada de eso significa nada.
        classify(walk, known);
        if (cancelled() || lost())
            return;
        if (!matchMoves() || cancelled() || lost())
            return;
        readAll();
        if (cancelled() || lost())
            return;
        finish(walk);
        if (cancelled())
            return;
        computeFullHashes();
    }

    void notAvailable()
    {
        summary_.available = false;
        store_.setCollectionAvailable(collection_.id, false);
    }

    bool rootIsThere() const
    {
        return QFileInfo(collection_.root).isDir() && folderIdentity(collection_.root) == root_
            && !(summary_.seen > 0
                && QDir(collection_.root).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System));
    }

    // El disco se ha ido a mitad del escaneo.
    bool lost()
    {
        if (rootIsThere())
            return false;
        notAvailable();
        return true;
    }

    // ¿No se ha podido mirar si esto está?
    bool isUnknown(const QString &key) const
    {
        if (rootUnknown_ || unknownFiles_.contains(key))
            return true;
        if (unknownDirs_.isEmpty())
            return false;
        QString dir = key;
        for (qsizetype at = dir.lastIndexOf(QLatin1Char('/')); at > 0; at = dir.lastIndexOf(QLatin1Char('/'))) {
            dir.truncate(at);
            if (unknownDirs_.contains(dir))
                return true;
        }
        return false;
    }

    FileKind kindOf(const QString &name) const
    {
        for (const auto &source : readers_.sources()) {
            if (source->isSidecar(name))
                return FileKind::Sidecar;
        }
        const FormatReader *reader = readers_.byExtension(extensionOf(name));
        if (!reader)
            return FileKind::Ignored;
        return reader->ambiguous() ? FileKind::Ambiguous : FileKind::Book;
    }

    // Compara lo que hay en el disco con lo que dice el catálogo (E-3).
    void classify(const WalkResult &walk, const QList<KnownFile> &known)
    {
        QHash<QString, KnownFile> byKey;
        byKey.reserve(known.size());
        for (const KnownFile &f : known)
            byKey.insert(f.pathKey, f);

        // En orden fijo, para que, si dos rutas chocan, gane siempre la misma; pero si una es la que
        // ya se conocía, es esa.
        QList<WalkEntry> entries = walk.files;
        std::sort(entries.begin(), entries.end(),
            [](const WalkEntry &a, const WalkEntry &b) { return a.path < b.path; });
        QHash<QString, QString> winners;
        winners.reserve(entries.size());
        for (const WalkEntry &entry : std::as_const(entries)) {
            const QString key = pathKey(entry.path);
            const auto it = winners.find(key);
            if (it == winners.end()) {
                winners.insert(key, entry.path);
                continue;
            }
            const auto record = byKey.constFind(key);
            if (record != byKey.constEnd() && record->path == entry.path)
                *it = entry.path;
        }

        QSet<qint64> seenIds;
        Store::Transaction transaction(store_);
        for (const WalkEntry &entry : std::as_const(entries)) {
            const QString key = pathKey(entry.path);
            if (winners.value(key) != entry.path) {
                clashes_ << entry.path;
                continue;
            }

            const auto it = byKey.constFind(key);
            if (it == byKey.constEnd()) {
                jobs_.append({ entry, std::nullopt, std::nullopt });
                continue;
            }
            const KnownFile &file = *it;
            seenIds.insert(file.id);
            const FormatReader *reader = readers_.byFormat(file.format);
            const bool sameContent = file.size == entry.size && file.mtimeMs == entry.mtimeMs;
            const bool oldReader = reader && reader->version() > file.readerVersion;
            if (!sameContent || file.retry) {
                // Puede ser otro fichero con el mismo nombre, o uno que no se había podido leer: se
                // decide por la huella.
                changed_.append({ entry, file, std::nullopt });
            } else if (oldReader || externals_->changed(file, entry.path)) {
                jobs_.append({ entry, file, file.quickHash });
            } else {
                // Igual que estaba. Si el registro es de otra forma Unicode de la misma
                // ruta, se guarda la que hay en el disco, que es con la que se abre.
                if (file.state == QLatin1String("desaparecido") || !file.accessible)
                    store_.markPresent(file.id);
                if (file.path != entry.path)
                    store_.relocateFile(file.id, collection_.id, entry.path, entry.mtimeMs);
            }
        }
        for (const KnownFile &f : known) {
            if (!seenIds.contains(f.id))
                orphans_.append(f);
        }
        transaction.commit();

        // Los ficheros cuyo registro no encaja con el disco hay que hashearlos antes de decidir.
        hashChanged();
    }

    // Un fichero con la ruta de siempre pero otro tamaño o fecha: si la huella rápida es la
    // misma, solo ha cambiado la fecha; si no, su registro queda huérfano hasta ver si el
    // contenido antiguo está en otro sitio.
    void hashChanged()
    {
        if (changed_.isEmpty())
            return;
        const QList<Job> hashed = hashJobs(changed_);
        if (cancelled())
            return;
        Store::Transaction transaction(store_);
        for (Job job : hashed) {
            const KnownFile file = *job.known;
            const bool touched = file.size != job.entry.size || file.mtimeMs != job.entry.mtimeMs;
            if (!job.quickHash && !touched) {
                jobs_.append(job); // lo de siempre, que sigue sin poderse leer
                continue;
            }
            if (job.quickHash && file.quickHash == job.quickHash && file.size == job.entry.size) {
                const bool fine = file.state == QLatin1String("presente")
                    || (file.state == QLatin1String("desaparecido") && !file.retry);
                if (!fine) {
                    jobs_.append(job);
                    continue;
                }
                store_.relocateFile(file.id, collection_.id, job.entry.path, job.entry.mtimeMs);
                if (externals_->changed(file, job.entry.path))
                    jobs_.append(job);
                continue;
            }
            job.known.reset();
            if (!file.quickHash) {
                // Nunca se había podido leer: puede ser un libro que se movió mientras tanto.
                job.placeholder = file;
                if (!job.quickHash)
                    job.known = file;
            } else {
                // Su contenido puede estar ahora en otro sitio. Si nadie lo reclama, es que se ha
                // modificado: lo resuelve `readAll`.
                replaced_.insert(pathKey(job.entry.path), file.id);
                orphans_.append(file);
            }
            jobs_.append(job);
        }
        transaction.commit();
    }

    QList<Job> hashJobs(const QList<Job> &jobs)
    {
        Pipeline<Job, Job> pipeline(
            jobs, threads_,
            [this](Job job) {
                job.hashTried = true;
                QFile device(collection_.root + QLatin1Char('/') + job.entry.path);
                // Los vacíos no tienen huella: no hay nada que los identifique.
                if (device.open(QIODevice::ReadOnly)) {
                    const qint64 size = device.size();
                    if (size > 0) {
                        job.quickHash = quickHash(device);
                        if (job.quickHash)
                            job.entry.size = size;
                    }
                }
                return job;
            },
            cancel_);
        QList<Job> out;
        for (;;) {
            QList<Job> batch = pipeline.take(500);
            if (batch.isEmpty())
                break;
            out += batch;
            report(ScanProgress::Stage::Matching, out.size(), jobs.size());
        }
        return out;
    }

    // Los huérfanos que tienen un contenido, en el orden en que se prefieren.
    struct Candidates {
        QHash<QString, QList<qsizetype>> recentByName;
        QList<qsizetype> recent; // los que estaban hasta ahora
        QHash<QString, QList<qsizetype>> oldByName;
        QList<qsizetype> old; // los que ya constaban como desaparecidos

        static qsizetype take(QList<qsizetype> &list, const QSet<qsizetype> &used)
        {
            while (!list.isEmpty()) {
                const qsizetype i = list.takeLast();
                if (!used.contains(i))
                    return i;
            }
            return -1;
        }
        static qsizetype take(
            QHash<QString, QList<qsizetype>> &byName, QList<qsizetype> &all, const QString &name, const QSet<qsizetype> &used)
        {
            // Entre varios iguales, mejor el que se llamaba así.
            if (const auto it = byName.find(name); it != byName.end()) {
                if (const qsizetype i = take(*it, used); i >= 0)
                    return i;
            }
            return take(all, used);
        }
    };

    // Un libro que salió de una carpeta cuando no se podía mirar en ella: entonces se tomó por una
    // copia, y ahora se ve que no está. Es el que se dio de alta mientras tanto, si el usuario no lo ha
    // tocado.
    void matchLate()
    {
        QHash<std::pair<quint64, qint64>, qsizetype> late;
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            const KnownFile &file = orphans_[i];
            if (!file.accessible && file.state != QLatin1String("desaparecido") && file.quickHash && !isUnknown(file.pathKey))
                late.insert({ *file.quickHash, file.size }, i);
        }
        if (late.isEmpty())
            return;
        QSet<qint64> missing;
        for (const KnownFile &file : std::as_const(orphans_))
            missing.insert(file.id);
        QSet<qsizetype> used;
        Store::Transaction transaction(store_);
        const QList<KnownFile> all = store_.knownFiles(collection_.id);
        for (const KnownFile &twin : all) {
            if (!twin.quickHash || twin.state != QLatin1String("presente") || missing.contains(twin.id))
                continue;
            const auto it = late.constFind({ *twin.quickHash, twin.size });
            if (it == late.constEnd() || used.contains(*it) || twin.id < orphans_[*it].id
                || !store_.discardUntouched(twin.id))
                continue;
            used.insert(*it);
            store_.relocateFile(orphans_[*it].id, collection_.id, twin.path, twin.mtimeMs);
            ++summary_.moved;
        }
        transaction.commit();
        if (used.isEmpty())
            return;
        QList<KnownFile> remaining;
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (!used.contains(i))
                remaining.append(orphans_[i]);
        }
        orphans_ = remaining;
    }

    // Empareja los registros huérfanos con los ficheros nuevos por su huella (E-5): la
    // identidad sigue al contenido y no a la ruta, así que se resuelven también los cambios
    // de nombre en cadena («Tomo 1» → «Tomo 2», «Tomo 2» → «Tomo 3»). Se aplica todo en una
    // transacción: o se mueven todos o ninguno.
    bool matchMoves()
    {
        matchLate();
        const bool unread = std::any_of(
            jobs_.cbegin(), jobs_.cend(), [](const Job &job) { return job.placeholder.has_value(); });
        if (jobs_.isEmpty() || (orphans_.isEmpty() && !unread))
            return true;

        QList<Job> needHash;
        QList<Job> ready;
        for (const Job &job : std::as_const(jobs_)) {
            if (job.known || job.quickHash || job.hashTried || orphans_.isEmpty())
                ready.append(job);
            else
                needHash.append(job);
        }
        if (!needHash.isEmpty()) {
            const QList<Job> hashed = hashJobs(needHash);
            if (cancelled())
                return false;
            if (lost())
                return false;
            ready += hashed;
        }

        QHash<std::pair<quint64, qint64>, Candidates> byContent;
        QHash<QString, qsizetype> byPath;
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            const KnownFile &file = orphans_[i];
            // De los que no se ha podido mirar si están, no se sabe si se han movido.
            if (isUnknown(file.pathKey))
                continue;
            byPath.insert(file.pathKey, i);
            if (!file.quickHash)
                continue;
            Candidates &c = byContent[{ *file.quickHash, file.size }];
            const QString name = file.pathKey.section(QLatin1Char('/'), -1);
            const bool recent = file.state != QLatin1String("desaparecido");
            (recent ? c.recent : c.old).append(i);
            (recent ? c.recentByName : c.oldByName)[name].append(i);
        }
        // «Faro.part2.rar», que estaba catalogado, y ahora hay un «Faro.part1.rar»: es el mismo libro.
        QHash<QString, qsizetype> byFirstVolume;
        for (auto it = laterVolumes_.cbegin(); it != laterVolumes_.cend(); ++it) {
            const auto orphan = byPath.constFind(it.key());
            if (orphan != byPath.constEnd() && orphans_[*orphan].state != QLatin1String("desaparecido"))
                byFirstVolume.insert(it.value(), *orphan);
        }

        struct Move {
            KnownFile file;
            Job job;
            bool newContent;
        };
        QList<Move> moves;
        QList<Job> rest;
        QSet<qsizetype> used;
        for (const Job &job : std::as_const(ready)) {
            if (job.known) {
                rest.append(job);
                continue;
            }
            qsizetype best = -1;
            std::optional<KnownFile> elsewhere;
            if (job.quickHash) {
                const QString name = pathKey(job.entry.path.section(QLatin1Char('/'), -1));
                const auto it = byContent.find({ *job.quickHash, job.entry.size });
                // Primero, los que estaban hasta ahora, de esta colección y de las demás; y solo después,
                // los que hace tiempo que faltan.
                if (it != byContent.end())
                    best = Candidates::take(it->recentByName, it->recent, name, used);
                if (best < 0)
                    elsewhere = moveSource(*job.quickHash, job.entry.size, true);
                if (best < 0 && !elsewhere && it != byContent.end())
                    best = Candidates::take(it->oldByName, it->old, name, used);
                if (best < 0 && !elsewhere)
                    elsewhere = moveSource(*job.quickHash, job.entry.size, false);
            }
            if (best < 0 && !elsewhere) {
                const auto volume = byFirstVolume.constFind(job.entry.path);
                if (volume != byFirstVolume.constEnd() && !used.contains(*volume)) {
                    used.insert(*volume);
                    moves.append({ orphans_[*volume], job, true });
                } else {
                    rest.append(job);
                }
                continue;
            }
            if (best >= 0)
                used.insert(best);
            moves.append({ best >= 0 ? orphans_[best] : *elsewhere, job, false });
        }

        Store::Transaction transaction(store_);
        QSet<QString> destinations;
        QList<Move> accepted;
        for (const Move &move : std::as_const(moves)) {
            // El que se dio de alta sin poder leerlo sobra, salvo que el usuario haya hecho algo con él.
            if (move.job.placeholder && !store_.discardUntouched(move.job.placeholder->id)) {
                Job job = move.job;
                job.known = job.placeholder;
                rest.append(job);
                for (qsizetype i = 0; i < orphans_.size(); ++i) {
                    if (orphans_[i].id == move.file.id)
                        used.remove(i);
                }
                continue;
            }
            accepted.append(move);
            destinations.insert(pathKey(move.job.entry.path));
        }
        // Se sueltan todas las rutas antes de asignar las nuevas, para que no choquen entre sí.
        for (const Move &move : std::as_const(accepted))
            store_.detachPath(move.file.id);
        // Un registro cuyo sitio ocupa ahora otro contenido, y que no se ha movido a ningún
        // lado, es una modificación del mismo fichero... salvo que su sitio lo haya ocupado
        // un libro movido: entonces ha desaparecido de verdad.
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (!used.contains(i) && destinations.contains(orphans_[i].pathKey))
                store_.detachPath(orphans_[i].id);
        }
        for (const Move &move : std::as_const(accepted)) {
            const WalkEntry &entry = move.job.entry;
            store_.relocateFile(move.file.id, collection_.id, entry.path, entry.mtimeMs);
            replaced_.remove(pathKey(entry.path));
            // Puede haber llegado a una biblioteca de Calibre, o haber salido de ella; y lo que se
            // dedujo de su nombre hay que deducirlo del nuevo.
            if (move.newContent || move.file.incomplete || move.file.state == QLatin1String("ilegible") || move.file.retry
                || externals_->changed(move.file, entry.path)) {
                Job job { entry, move.file, move.newContent ? std::nullopt : move.file.quickHash };
                job.moved = true;
                rest.append(job);
            }
        }
        transaction.commit();
        summary_.moved += accepted.size();

        QList<KnownFile> remaining;
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (!used.contains(i))
                remaining.append(orphans_[i]);
        }
        orphans_ = remaining;
        jobs_ = rest;
        return true;
    }

    void readAll()
    {
        // Lo que queda en una ruta que ya existía es el mismo fichero modificado (M-3).
        QHash<qint64, qsizetype> orphanAt;
        for (qsizetype i = 0; i < orphans_.size(); ++i)
            orphanAt.insert(orphans_[i].id, i);
        QSet<qsizetype> adopted;
        for (Job &job : jobs_) {
            if (job.known)
                continue;
            if (job.placeholder) {
                job.known = job.placeholder;
                continue;
            }
            const auto replaced = replaced_.constFind(pathKey(job.entry.path));
            if (replaced == replaced_.constEnd())
                continue;
            const auto at = orphanAt.constFind(*replaced);
            if (at == orphanAt.constEnd() || adopted.contains(*at))
                continue;
            job.known = orphans_[*at];
            adopted.insert(*at);
        }
        QList<KnownFile> remaining;
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (!adopted.contains(i))
                remaining.append(orphans_[i]);
        }
        orphans_ = remaining;

        // Primero los formatos que traen metadatos: con los autores que se aprenden de
        // ellos se interpreta mejor el nombre de los que no los traen.
        QList<Job> rich, plain;
        for (Job &job : jobs_) {
            const FormatReader *reader = readers_.byExtension(extensionOf(job.entry.path));
            (reader && reader->extractsMetadata() ? rich : plain).append(std::move(job));
        }
        total_ = rich.size() + plain.size();
        readBatch(rich);
        if (!cancelled() && rootIsThere())
            readBatch(plain);
    }

    void readBatch(const QList<Job> &jobs)
    {
        if (jobs.isEmpty())
            return;
        Pipeline<Job, Processed> pipeline(
            jobs, threads_,
            [this](Job job) { return processFile(collection_.root, std::move(job), readers_, *externals_); }, cancel_);
        for (;;) {
            const QList<Processed> batch = pipeline.take(options_.batchSize);
            if (batch.isEmpty())
                break;
            // Si se ha ido el disco, que no se puedan leer no quiere decir nada.
            const bool trouble = std::any_of(batch.cbegin(), batch.cend(),
                [](const Processed &p) { return p.vanished || (p.file.unreadable && p.file.retry); });
            if (trouble && !rootIsThere())
                break;
            // Esto mira en otros discos, que pueden ser lentos: antes de empezar a escribir.
            QList<std::optional<KnownFile>> sources;
            for (const Processed &p : batch) {
                std::optional<KnownFile> source;
                if (!p.job.known && !p.vanished && p.file.quickHash) {
                    source = moveSource(*p.file.quickHash, p.file.size, true);
                    if (!source)
                        source = moveSource(*p.file.quickHash, p.file.size, false);
                }
                sources.append(source);
            }
            Store::Transaction transaction(store_);
            for (qsizetype i = 0; i < batch.size(); ++i)
                store(batch[i], sources[i]);
            transaction.commit();
            done_ += batch.size();
            report(ScanProgress::Stage::Reading, done_, total_);
            giveWay();
        }
    }

    // SQLite no reparte los turnos: quien espera para escribir se duerme un rato entre intento e intento,
    // y con transacciones seguidas no encontraría nunca el hueco.
    void giveWay() const
    {
        for (int waited = 0; waited < 400 && options_.othersWaiting && options_.othersWaiting() && !cancelled(); waited += 10)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    void store(const Processed &p, const std::optional<KnownFile> &source)
    {
        // Se ha borrado, o ha cambiado de nombre, mientras se escaneaba: lo dirá el siguiente escaneo.
        if (p.vanished)
            return;
        if (p.job.known) {
            const KnownFile &file = *p.job.known;
            // Lo que dice de él Calibre no se puede leer ahora, y él no ha cambiado: se queda lo que se sabía.
            if ((p.externalFailed || externals_->unknown(p.file.path)) && !p.file.unreadable && file.externalSignature
                && p.file.quickHash == file.quickHash && file.state == QLatin1String("presente"))
                return;
            store_.clearFileIssues(file.id);
            if (p.file.unreadable)
                store_.markUnreadable(file.id, p.file);
            else
                store_.updateBook(file.id, p.file, resolveProcessed(p));
            // Que lo ilegible siga ilegible no es un cambio.
            if (!p.job.moved && !(p.file.unreadable && file.state == QLatin1String("ilegible")))
                ++summary_.updated;
            if (p.issue)
                recordIssue(file.id, p);
            return;
        }

        // Un fichero nuevo puede venir de otra colección (E-5).
        if (source) {
            store_.relocateFile(source->id, collection_.id, p.file.path, p.file.mtimeMs);
            // Los metadatos externos son los de su sitio nuevo; las correcciones se conservan.
            if (!p.file.unreadable)
                store_.updateBook(source->id, p.file, resolveProcessed(p));
            ++summary_.moved;
            return;
        }
        const ResolvedBook book = resolveProcessed(p);
        const qint64 id = store_.insertBook(collection_.id, p.file, book);
        ++summary_.added;
        if (p.issue)
            recordIssue(id, p);
    }

    ResolvedBook resolveProcessed(const Processed &p) const
    {
        const QString source = p.external ? externals_->source(p.file.path) : QString();
        return resolveBook(p.metadata, p.external, source, p.file.path, known_);
    }

    void recordIssue(qint64 fileId, const Processed &p)
    {
        Issue issue;
        issue.collectionId = collection_.id;
        issue.fileId = fileId;
        issue.path = p.file.path;
        issue.type = *p.issue;
        issue.details = p.issueDetails;
        store_.addIssue(issue);
        if (p.file.unreadable)
            ++summary_.unreadable;
    }

    // Un registro de otra colección con el mismo contenido y que ya no está en su sitio: `recent`, uno
    // que estaba hasta ahora; si no, uno que ya constaba como desaparecido.
    std::optional<KnownFile> moveSource(quint64 hash, qint64 size, bool recent)
    {
        // Se buscan una vez: con muchos ficheros idénticos, mirarlos todos por cada uno sería eterno.
        const auto key = std::make_pair(hash, size);
        auto it = gone_.find(key);
        if (it == gone_.end()) {
            it = gone_.insert(key, {});
            const QList<KnownFile> candidates = store_.filesByQuickHash(hash, size, collection_.id);
            for (const KnownFile &file : candidates) {
                if (isGone(file))
                    (file.state == QLatin1String("desaparecido") ? it->second : it->first).append(file.id);
            }
        }
        // Desde entonces puede haber vuelto, o haber cambiado su registro: se mira otra vez al usarlo.
        QList<qint64> &ids = recent ? it->first : it->second;
        while (!ids.isEmpty()) {
            const std::optional<KnownFile> file = store_.knownFile(ids.takeFirst());
            if (file && file->collectionId != collection_.id && file->quickHash == hash && file->size == size
                && isGone(*file))
                return file;
        }
        return std::nullopt;
    }

    // Se mira ahora, y no se hace caso de si se podía mirar la última vez: el disco puede haber vuelto.
    bool isGone(const KnownFile &file)
    {
        const std::optional<Collection> other = otherCollection(file.collectionId);
        // Una raíz vacía puede ser un disco sin montar. Si no se puede mirar, se cree lo que se sabía.
        if (!other)
            return file.state == QLatin1String("desaparecido");
        const QString path = other->root + QLatin1Char('/') + file.path;
        if (definitelyMissing(path))
            return true;
        // En su sitio hay algo; pero puede ser otro libro, que se ha guardado encima.
        const QFileInfo info(path);
        if (!info.isFile() || (info.size() == file.size && info.lastModified().toMSecsSinceEpoch() == file.mtimeMs))
            return false;
        QFile device(path);
        if (!device.open(QIODevice::ReadOnly))
            return false;
        if (device.size() != file.size)
            return true;
        const std::optional<quint64> now = quickHash(device);
        return now && now != file.quickHash;
    }

    // La colección, si se puede mirar en ella. Se recuerda un momento: en una red lenta, preguntarlo por
    // cada fichero sería eterno.
    std::optional<Collection> otherCollection(qint64 id)
    {
        auto it = others_.find(id);
        if (it == others_.end() || it->second.hasExpired(2000)) {
            std::optional<Collection> other = store_.collection(id);
            if (other && (!QFileInfo(other->root).isDir() || QDir(other->root).isEmpty()))
                other.reset();
            QElapsedTimer now;
            now.start();
            it = others_.insert(id, { other, now });
        }
        return it->first;
    }

    // Marca lo que ha desaparecido y anota los problemas de carpetas y nombres.
    void finish(const WalkResult &walk)
    {
        Store::Transaction transaction(store_);
        for (const KnownFile &file : std::as_const(orphans_)) {
            // Está en una carpeta que no se ha podido mirar: no se sabe si sigue ahí.
            if (isUnknown(file.pathKey)) {
                if (file.accessible)
                    store_.setAccessible(file.id, false);
                continue;
            }
            if (file.state != QLatin1String("desaparecido")) {
                store_.markMissing(file.id);
                ++summary_.missing;
            }
        }

        store_.clearLooseIssues(collection_.id);
        const auto loose = [&](const QString &path, IssueType type) {
            Issue issue;
            issue.collectionId = collection_.id;
            issue.path = path;
            issue.type = type;
            store_.addIssue(issue);
        };
        for (const QString &dir : walk.unreadableDirs)
            loose(dir, IssueType::UnreadableDir);
        for (const QString &name : walk.invalidNames)
            loose(name, IssueType::InvalidName);
        for (const QString &path : std::as_const(clashes_))
            loose(path, IssueType::NameClash);
        const QStringList badExternals = externals_->unreadable();
        for (const QString &path : badExternals)
            loose(path, IssueType::Corrupt);
        store_.markCollectionScanned(collection_.id, QDateTime::currentDateTimeUtc());
        transaction.commit();
    }

    // La huella completa, solo de los que coinciden en la rápida (E-4, E-6).
    void computeFullHashes()
    {
        const QList<KnownFile> files = store_.filesNeedingFullHash(collection_.id);
        if (files.isEmpty())
            return;
        struct Hashed {
            qint64 id;
            std::optional<quint64> hash;
        };
        QHash<qint64, QString> roots;
        const QList<Collection> collections = store_.collections();
        for (const Collection &c : collections)
            roots.insert(c.id, c.root);

        Pipeline<KnownFile, Hashed> pipeline(
            files, threads_,
            [this, roots](KnownFile file) {
                Hashed out { file.id, std::nullopt };
                QFile device(roots.value(file.collectionId) + QLatin1Char('/') + file.path);
                if (device.open(QIODevice::ReadOnly) && device.size() == file.size)
                    out.hash = fullHash(device, cancel_);
                return out;
            },
            cancel_);
        qint64 done = 0;
        for (;;) {
            const QList<Hashed> batch = pipeline.take(options_.batchSize);
            if (batch.isEmpty())
                break;
            Store::Transaction transaction(store_);
            for (const Hashed &h : batch) {
                if (h.hash) {
                    store_.setFullHash(h.id, *h.hash);
                    ++summary_.hashed;
                }
            }
            transaction.commit();
            done += batch.size();
            report(ScanProgress::Stage::Hashing, done, files.size());
        }
    }

    Store &store_;
    const ReaderRegistry &readers_;
    Options options_;
    Collection collection_;
    const std::atomic<bool> *cancel_;
    const std::function<void(const ScanProgress &)> &progress_;
    KnownAuthor known_;
    std::unique_ptr<Externals> externals_;
    int threads_ = 1;

    ScanSummary summary_;
    QList<Job> jobs_;       // lo que hay que leer
    QList<Job> changed_;    // misma ruta, otro tamaño o fecha
    QList<KnownFile> orphans_; // registros sin fichero en el disco
    FolderIdentity root_;
    // Lo que no se ha podido mirar, por su clave.
    bool rootUnknown_ = false;
    QSet<QString> unknownDirs_;
    QSet<QString> unknownFiles_;
    QHash<QString, QString> laterVolumes_; // clave de un volumen que no cuenta → el primero de los suyos
    // Por huella y tamaño, los registros de otras colecciones que ya no están en su sitio: los que
    // estaban hasta ahora, y los que ya constaban como desaparecidos.
    QHash<std::pair<quint64, qint64>, std::pair<QList<qint64>, QList<qint64>>> gone_;
    QHash<qint64, std::pair<std::optional<Collection>, QElapsedTimer>> others_;
    QHash<QString, qint64> replaced_; // ruta → registro que la ocupaba con otro contenido
    QStringList clashes_;
    qint64 done_ = 0;
    qint64 total_ = 0;
};

Scanner::Scanner(Store &store, const ReaderRegistry &readers, const Options &options)
    : store_(store)
    , readers_(readers)
    , options_(options)
{
}

Scanner::Scanner(Store &store, const ReaderRegistry &readers)
    : Scanner(store, readers, Options())
{
}

ScanSummary Scanner::scan(qint64 collectionId, const std::atomic<bool> *cancel,
    const std::function<void(const ScanProgress &)> &progress)
{
    const std::optional<Collection> collection = store_.collection(collectionId);
    if (!collection)
        throw Error(QStringLiteral("La colección no existe."));
    // De uno en uno, también entre programas: cada uno parte de lo que sabía al empezar.
    QLockFile lock(store_.scanLockPath());
    if (!acquireLock(lock, 0) && lock.error() == QLockFile::LockFailedError) {
        ScanSummary summary;
        summary.busy = true;
        return summary;
    }
    // Antes de que los dé por desaparecidos.
    const int finished = finishInterruptedCleanup(store_);
    ScanSummary summary = Run(*this, *collection, cancel, progress).execute();
    summary.finishedCleanup = finished;
    return summary;
}

} // namespace libros
