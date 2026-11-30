#include "libros/Scanner.hpp"

#include "libros/AuthorNames.hpp"
#include "libros/DirectoryWalker.hpp"
#include "libros/Errors.hpp"
#include "libros/FileNames.hpp"
#include "libros/Hash.hpp"
#include "libros/Text.hpp"

#include "NativePath.hpp"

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
#include <filesystem>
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
};

struct Processed {
    Job job;
    FileData file;
    BookMetadata metadata;
    std::optional<BookMetadata> external;
    std::optional<IssueType> issue;
    QString issueDetails;
};

// Lo que dicen las fuentes externas de una colección: manda la primera que conozca el libro.
class Externals {
public:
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

    std::optional<BookMetadata> metadata(const QString &path) const
    {
        for (const auto &[id, external] : list_) {
            if (external->signature(path))
                return external->metadata(path);
        }
        return std::nullopt;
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
    out.external = externals.metadata(job.entry.path);

    const auto fail = [&](IssueType type, const QString &details = {}) {
        out.issue = type;
        out.issueDetails = details;
        out.file.unreadable = true;
        out.file.retry = isTransient(type);
    };

    QFile device(root + QLatin1Char('/') + job.entry.path);
    if (!device.open(QIODevice::ReadOnly)) {
        fail(device.error() == QFileDevice::PermissionsError ? IssueType::NoPermission : IssueType::ReadError,
            device.errorString());
        out.job = std::move(job);
        return out;
    }
    if (device.size() == 0) {
        fail(IssueType::Empty);
        out.job = std::move(job);
        return out;
    }
    // El fichero puede haber crecido desde que se recorrió la carpeta; vale el de ahora.
    out.file.size = device.size();
    if (!out.file.quickHash)
        out.file.quickHash = quickHash(device);
    if (!out.file.quickHash || !device.seek(0)) {
        fail(IssueType::ReadError, device.errorString());
        out.job = std::move(job);
        return out;
    }

    const QByteArray head = device.read(signatureSize);
    const FormatReader *reader = readers.find(extension, head);
    if (!reader) {
        fail(IssueType::WrongFormat);
        out.job = std::move(job);
        return out;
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
    out.job = std::move(job);
    return out;
}

// El sistema asegura que no existe. Si no deja mirar (permisos, red), no se sabe, y no
// cuenta como que falte.
bool definitelyMissing(const QString &path)
{
    std::error_code error;
    return std::filesystem::status(toNativePath(path), error).type() == std::filesystem::file_type::not_found;
}

// «Título.part1.rar», «Título.part2.rar»...: son un solo libro. Se deja el primer volumen que
// haya, que no siempre es el 1: a veces falta, o es un .exe que se descomprime solo.
void keepFirstVolumes(QList<WalkEntry> &files)
{
    static const QRegularExpression re(QStringLiteral("^(.*)\\.part(\\d{1,6})\\.rar$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    QHash<QString, int> first;
    for (const WalkEntry &entry : std::as_const(files)) {
        const auto m = re.match(entry.path);
        if (!m.hasMatch())
            continue;
        const QString book = pathKey(m.captured(1));
        const int volume = m.captured(2).toInt();
        if (!first.contains(book) || volume < first.value(book))
            first.insert(book, volume);
    }
    if (first.isEmpty())
        return;
    files.removeIf([&](const WalkEntry &entry) {
        const auto m = re.match(entry.path);
        return m.hasMatch() && m.captured(2).toInt() > first.value(pathKey(m.captured(1)));
    });
}

// Completa con el nombre del fichero lo que falte (M-2).
ResolvedBook resolve(const Processed &p, const Externals &externals, const KnownAuthor &known)
{
    const QString &path = p.file.path;
    ResolvedBook book;
    book.extracted = p.metadata;
    book.external = p.external;
    if (p.external)
        book.externalSource = externals.source(path);
    book.current = p.external ? mergeMetadata(p.metadata, *p.external) : p.metadata;
    const BookMetadata &m = book.current;
    book.title = m.title;
    book.series = m.series;
    book.seriesIndex = m.seriesIndex;
    for (const Contributor &c : m.contributors) {
        const AuthorName name = parseAuthor(c.name, c.fileAs);
        if (!name.isEmpty() && !(c.role == Role::Author && isPlaceholderAuthor(name.key)))
            book.people.append({ name, c.role });
    }
    const bool hasAuthor = std::any_of(book.people.cbegin(), book.people.cend(),
        [](const auto &person) { return person.second == Role::Author; });
    if (!book.title.isEmpty() && hasAuthor)
        return book;

    book.incomplete = true;
    const NameGuess guess = guessFromPath(path, known);
    if (book.title.isEmpty())
        book.title = guess.title.isEmpty() ? path.section(QLatin1Char('/'), -1) : guess.title;
    if (!hasAuthor && !guess.author.isEmpty()) {
        const QStringList names = splitAuthors(guess.author);
        for (const QString &n : names) {
            const AuthorName name = parseAuthor(n);
            if (!name.isEmpty() && !isPlaceholderAuthor(name.key))
                book.people.append({ name, Role::Author });
        }
    }
    if (book.series.isEmpty() && !guess.series.isEmpty()) {
        book.series = guess.series;
        book.seriesIndex = guess.seriesIndex;
    }
    return book;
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
            summary_.available = false;
            store_.setCollectionAvailable(collection_.id, false);
            return;
        }
        store_.setCollectionAvailable(collection_.id, true);
        keepFirstVolumes(walk.files);
        summary_.seen = walk.files.size();
        externals_ = std::make_unique<Externals>(readers_, collection_.root, walk);

        classify(walk, known);
        if (cancelled())
            return;
        if (!orphans_.isEmpty() && !jobs_.isEmpty() && !matchMoves())
            return;
        if (cancelled())
            return;
        readAll();
        if (cancelled())
            return;
        finish(walk);
        if (cancelled())
            return;
        computeFullHashes();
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

        QSet<QString> seenKeys;
        seenKeys.reserve(walk.files.size());
        QSet<qint64> seenIds;
        Store::Transaction transaction(store_);
        // En orden fijo, para que, si dos rutas chocan, gane siempre la misma.
        QList<WalkEntry> entries = walk.files;
        std::sort(entries.begin(), entries.end(),
            [](const WalkEntry &a, const WalkEntry &b) { return a.path < b.path; });
        for (const WalkEntry &entry : std::as_const(entries)) {
            const QString key = pathKey(entry.path);
            if (seenKeys.contains(key)) {
                clashes_ << entry.path;
                continue;
            }
            seenKeys.insert(key);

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
            if (!sameContent) {
                // Puede ser otro fichero con el mismo nombre: se decide por la huella.
                changed_.append({ entry, file, std::nullopt });
            } else if (file.retry || oldReader || file.externalSignature != externals_->signature(entry.path)) {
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
        for (const Job &job : hashed) {
            const KnownFile &file = *job.known;
            const bool same = job.quickHash && file.quickHash == job.quickHash && file.size == job.entry.size;
            if (same && !file.retry) {
                store_.relocateFile(file.id, collection_.id, job.entry.path, job.entry.mtimeMs);
                if (file.externalSignature != externals_->signature(job.entry.path))
                    jobs_.append(job);
                continue;
            }
            if (!job.quickHash) {
                jobs_.append(job); // no se puede leer: se anotará la incidencia en su sitio
                continue;
            }
            orphans_.append(file);
            replaced_.insert(pathKey(job.entry.path), file);
            jobs_.append({ job.entry, std::nullopt, job.quickHash });
        }
        transaction.commit();
    }

    QList<Job> hashJobs(const QList<Job> &jobs)
    {
        Pipeline<Job, Job> pipeline(
            jobs, threads_,
            [this](Job job) {
                QFile device(collection_.root + QLatin1Char('/') + job.entry.path);
                if (device.open(QIODevice::ReadOnly)) {
                    job.entry.size = device.size();
                    job.quickHash = quickHash(device);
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

    // Empareja los registros huérfanos con los ficheros nuevos por su huella (E-5): la
    // identidad sigue al contenido y no a la ruta, así que se resuelven también los cambios
    // de nombre en cadena («Tomo 1» → «Tomo 2», «Tomo 2» → «Tomo 3»). Se aplica todo en una
    // transacción: o se mueven todos o ninguno.
    bool matchMoves()
    {
        QList<Job> needHash;
        QList<Job> ready;
        for (const Job &job : std::as_const(jobs_)) {
            if (job.known || job.quickHash)
                ready.append(job);
            else
                needHash.append(job);
        }
        if (!needHash.isEmpty()) {
            const QList<Job> hashed = hashJobs(needHash);
            if (cancelled())
                return false;
            ready += hashed;
        }

        QMultiHash<quint64, qsizetype> byHash;
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (orphans_[i].quickHash)
                byHash.insert(*orphans_[i].quickHash, i);
        }

        struct Move {
            KnownFile file;
            WalkEntry entry;
        };
        QList<Move> moves;
        QList<Job> rest;
        QSet<qsizetype> used;
        for (const Job &job : std::as_const(ready)) {
            qsizetype best = -1;
            if (!job.known && job.quickHash) {
                const QString name = pathKey(job.entry.path.section(QLatin1Char('/'), -1));
                const QList<qsizetype> candidates = byHash.values(*job.quickHash);
                for (const qsizetype i : candidates) {
                    if (used.contains(i) || orphans_[i].size != job.entry.size)
                        continue;
                    // Entre varios iguales, mejor el que se llamaba así.
                    if (best < 0 || orphans_[i].pathKey.section(QLatin1Char('/'), -1) == name)
                        best = i;
                }
            }
            if (best < 0) {
                rest.append(job);
                continue;
            }
            used.insert(best);
            moves.append({ orphans_[best], job.entry });
        }

        Store::Transaction transaction(store_);
        // Se sueltan todas las rutas antes de asignar las nuevas, para que no choquen entre sí.
        for (const Move &move : std::as_const(moves))
            store_.detachPath(move.file.id);
        // Un registro cuyo sitio ocupa ahora otro contenido, y que no se ha movido a ningún
        // lado, es una modificación del mismo fichero... salvo que su sitio lo haya ocupado
        // un libro movido: entonces ha desaparecido de verdad.
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (used.contains(i))
                continue;
            const bool takenByMove = std::any_of(moves.cbegin(), moves.cend(),
                [&](const Move &m) { return pathKey(m.entry.path) == orphans_[i].pathKey; });
            if (takenByMove)
                store_.detachPath(orphans_[i].id);
        }
        for (const Move &move : std::as_const(moves)) {
            store_.relocateFile(move.file.id, collection_.id, move.entry.path, move.entry.mtimeMs);
            replaced_.remove(pathKey(move.entry.path));
            // Puede haber llegado a una biblioteca de Calibre, o haber salido de ella.
            if (move.file.externalSignature != externals_->signature(move.entry.path))
                rest.append({ move.entry, move.file, move.file.quickHash });
        }
        summary_.moved += moves.size();

        QList<KnownFile> remaining;
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (!used.contains(i))
                remaining.append(orphans_[i]);
        }
        orphans_ = remaining;
        jobs_ = rest;
        transaction.commit();
        return true;
    }

    void readAll()
    {
        // Lo que queda en una ruta que ya existía es el mismo fichero modificado (M-3).
        for (Job &job : jobs_) {
            if (job.known)
                continue;
            const auto it = replaced_.constFind(pathKey(job.entry.path));
            if (it == replaced_.constEnd())
                continue;
            const qsizetype i = orphanIndex(it->id);
            if (i < 0)
                continue;
            job.known = orphans_.takeAt(i);
        }

        // Primero los formatos que traen metadatos: con los autores que se aprenden de
        // ellos se interpreta mejor el nombre de los que no los traen.
        QList<Job> rich, plain;
        for (Job &job : jobs_) {
            const FormatReader *reader = readers_.byExtension(extensionOf(job.entry.path));
            (reader && reader->extractsMetadata() ? rich : plain).append(std::move(job));
        }
        total_ = rich.size() + plain.size();
        readBatch(rich);
        if (!cancelled())
            readBatch(plain);
    }

    qsizetype orphanIndex(qint64 id) const
    {
        for (qsizetype i = 0; i < orphans_.size(); ++i) {
            if (orphans_[i].id == id)
                return i;
        }
        return -1;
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
            Store::Transaction transaction(store_);
            for (const Processed &p : batch)
                store(p);
            transaction.commit();
            done_ += batch.size();
            report(ScanProgress::Stage::Reading, done_, total_);
        }
    }

    void store(const Processed &p)
    {
        if (p.job.known) {
            const KnownFile &file = *p.job.known;
            store_.clearFileIssues(file.id);
            if (p.file.unreadable)
                store_.markUnreadable(file.id, p.file);
            else
                store_.updateBook(file.id, p.file, resolve(p, *externals_, known_));
            ++summary_.updated;
            if (p.issue)
                recordIssue(file.id, p);
            return;
        }

        // Un fichero nuevo puede venir de otra colección (E-5).
        if (p.file.quickHash) {
            if (const auto source = moveSource(*p.file.quickHash, p.file.size)) {
                store_.relocateFile(source->id, collection_.id, p.file.path, p.file.mtimeMs);
                // Los metadatos externos son los de su sitio nuevo; las correcciones se conservan.
                if (!p.file.unreadable)
                    store_.updateBook(source->id, p.file, resolve(p, *externals_, known_));
                ++summary_.moved;
                return;
            }
        }
        const ResolvedBook book = resolve(p, *externals_, known_);
        const qint64 id = store_.insertBook(collection_.id, p.file, book);
        ++summary_.added;
        if (p.issue)
            recordIssue(id, p);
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

    // Un registro de otra colección con el mismo contenido y que ya no está en su sitio. Si
    // su colección no está accesible no se puede saber, y se trata como una copia.
    std::optional<KnownFile> moveSource(quint64 hash, qint64 size)
    {
        const QList<KnownFile> candidates = store_.filesByQuickHash(hash, size);
        for (const KnownFile &file : candidates) {
            if (file.collectionId == collection_.id)
                continue;
            if (file.state == QLatin1String("desaparecido"))
                return file;
            const std::optional<Collection> other = store_.collection(file.collectionId);
            if (!other || !other->available || !file.accessible)
                continue;
            // Una raíz vacía puede ser un disco sin montar.
            if (QFileInfo(other->root).isDir() && !QDir(other->root).isEmpty()
                && definitelyMissing(other->root + QLatin1Char('/') + file.path))
                return file;
        }
        return std::nullopt;
    }

    // Marca lo que ha desaparecido y anota los problemas de carpetas y nombres.
    void finish(const WalkResult &walk)
    {
        QStringList blocked;
        for (const QString &dir : walk.unreadableDirs)
            blocked << pathKey(dir) + QLatin1Char('/');

        Store::Transaction transaction(store_);
        for (const KnownFile &file : std::as_const(orphans_)) {
            // Está en una carpeta que no se ha podido mirar: no se sabe si sigue ahí.
            const bool unknown = std::any_of(blocked.cbegin(), blocked.cend(),
                [&](const QString &dir) { return file.pathKey.startsWith(dir); });
            if (unknown) {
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
    QHash<QString, KnownFile> replaced_; // ruta → registro que la ocupaba con otro contenido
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
    return Run(*this, *collection, cancel, progress).execute();
}

} // namespace libros
