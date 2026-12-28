#include "libros/covers/CoverLoader.hpp"

#include "libros/WatchedFile.hpp"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace libros::covers {

namespace {

constexpr size_t maxPending = 200;
constexpr qint64 maxCoverFile = 32 * 1024 * 1024;
// Una imagen más grande que esto no es una portada, y decodificarla llenaría la memoria.
constexpr int maxSide = 20000;
constexpr qint64 maxPixels = 50'000'000;
// Un JPEG progresivo lleva unas decenas de barridos; con miles, decodificarlo no acaba nunca.
constexpr int maxScans = 200;

// Las de hasta la versión 0.3 eran de este tamaño, y se guardaban sin nada detrás de la huella.
constexpr QSize olderSize { 240, 360 };
const QString currentSuffix = QStringLiteral("-720");

// Solo formatos de imagen corrientes, reconocidos aquí. Si lo hace Qt, prueba todos los
// complementos que haya instalados (PSD, RAW, TGA...), que no hacen falta y que serían una
// puerta más para ficheros hostiles.
QByteArray imageFormat(const QByteArray &data)
{
    if (data.startsWith("\xFF\xD8\xFF"))
        return "jpeg";
    if (data.startsWith("\x89PNG\r\n\x1A\n"))
        return "png";
    if (data.startsWith("GIF87a") || data.startsWith("GIF89a"))
        return "gif";
    if (data.startsWith("RIFF") && data.mid(8, 4) == "WEBP")
        return "webp";
    if (data.startsWith("BM"))
        return "bmp";
    return {};
}

QImage decode(const QByteArray &data)
{
    const QByteArray format = imageFormat(data);
    if (format.isEmpty() || !QImageReader::supportedImageFormats().contains(format))
        return {};
    if (format == "jpeg" && data.count("\xFF\xDA") > maxScans)
        return {};
    QByteArray copy = data;
    QBuffer buffer(&copy);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, format);
    reader.setAutoDetectImageFormat(false);
    const QSize size = reader.size();
    if (size.isValid() && (size.width() > maxSide || size.height() > maxSide || qint64(size.width()) * size.height() > maxPixels))
        return {};
    reader.setAutoTransform(true); // las hechas con un móvil llevan apuntado cómo se giran
    // Decodificar ya en pequeño es mucho más rápido en JPEG.
    if (size.isValid()
        && (size.width() > CoverLoader::thumbnailSize.width() || size.height() > CoverLoader::thumbnailSize.height()))
        reader.setScaledSize(size.scaled(CoverLoader::thumbnailSize, Qt::KeepAspectRatio));
    QImage image = reader.read();
    if (image.isNull())
        return {};
    if (image.width() > CoverLoader::thumbnailSize.width() || image.height() > CoverLoader::thumbnailSize.height())
        image = image.scaled(CoverLoader::thumbnailSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    // Una imagen de un punto, o una raya, es un adorno y no una portada.
    if (image.width() < 20 || image.height() < 20)
        return {};
    if (!image.hasAlphaChannel())
        return image;
    // El JPEG en que se guarda no tiene transparencia: que se vea igual ahora que cuando salga de la caché.
    QImage opaque(image.size(), QImage::Format_RGB32);
    opaque.fill(Qt::white);
    QPainter(&opaque).drawImage(0, 0, image);
    return opaque;
}

} // namespace

CoverLoader::CoverLoader(const QString &cacheFolder, std::shared_ptr<const ReaderRegistry> readers, QObject *parent)
    : QObject(parent)
    , folder_(cacheFolder)
    , readers_(std::move(readers))
{
    QDir().mkpath(folder_);
    const unsigned count = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
    for (unsigned i = 0; i < count; ++i)
        threads_.emplace_back([this] { run(); });
}

CoverLoader::~CoverLoader()
{
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
        pending_.clear();
    }
    wake_.notify_all();
    for (std::thread &t : threads_)
        t.join();
}

QString CoverLoader::defaultCacheFolder()
{
    return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/portadas");
}

void CoverLoader::request(qint64 workId, const FileLocation &file)
{
    qint64 forgotten = 0;
    {
        const std::lock_guard lock(mutex_);
        pending_.push_back({ workId, file });
        if (pending_.size() > maxPending) {
            forgotten = pending_.front().workId;
            pending_.erase(pending_.begin());
        }
    }
    wake_.notify_one();
    if (forgotten)
        emit dropped(forgotten);
}

void CoverLoader::run()
{
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stop_ || !pending_.empty(); });
            if (stop_)
                return;
            job = pending_.back();
            pending_.pop_back();
        }
        emit ready(job.workId, load(job.file));
    }
}

QString CoverLoader::cachePath(const FileLocation &file, const QString &suffix) const
{
    const QString name = QStringLiteral("%1").arg(file.coverKey, 16, 16, QLatin1Char('0'));
    return folder_ + QLatin1Char('/') + name.left(2) + QLatin1Char('/') + name + suffix + QStringLiteral(".jpg");
}

QImage CoverLoader::load(const FileLocation &file) const
{
    // Sin huella no se sabe si la portada guardada es de este libro.
    const QString cached = file.coverKey ? cachePath(file, currentSuffix) : QString();
    if (!cached.isEmpty() && QFileInfo::exists(cached)) {
        QImage image;
        // Un fichero vacío es que ya se miró y no tenía portada.
        if (QFileInfo(cached).size() == 0 || image.load(cached, "JPEG"))
            return image;
    }
    // Una de las de antes vale si no hubo que reducirla, o si no había portada. Si no, se vuelve a sacar del libro.
    const QString older = file.coverKey ? cachePath(file, {}) : QString();
    QImage small;
    if (!older.isEmpty() && QFileInfo::exists(older)) {
        if (QFileInfo(older).size() == 0)
            return {};
        if (small.load(older, "JPEG") && small.width() < olderSize.width() && small.height() < olderSize.height())
            return small;
    }
    bool certain = true;
    const QImage image = extract(file, certain);
    if (image.isNull() && !certain && !small.isNull())
        return small; // el disco no está: mejor borrosa que ninguna
    if (!cached.isEmpty() && certain) {
        QDir().mkpath(QFileInfo(cached).absolutePath());
        QSaveFile out(cached);
        if (out.open(QIODevice::WriteOnly)) {
            if (!image.isNull())
                image.save(&out, "JPEG", 82);
            if (out.commit())
                QFile::remove(older);
        }
    }
    return image;
}

QImage CoverLoader::extract(const FileLocation &file, bool &certain) const
{
    const auto isPlain = [](const QString &path) { return QFileInfo(path).isFile(); }; // ni tuberías ni dispositivos
    if (const FormatReader *reader = readers_->byFormat(file.format)) {
        WatchedFile device(file.path);
        if (isPlain(file.path) && device.open(QIODevice::ReadOnly)) {
            const QImage image = decode(reader->cover(device, file.coverPath));
            if (!image.isNull())
                return image;
            certain = !device.failed;
        } else {
            certain = false; // quizá el disco no está: no se apunta que no tiene portada
        }
    }
    if (file.external) {
        const QString folder = file.path.left(file.path.lastIndexOf(QLatin1Char('/')) + 1);
        for (const auto &source : readers_->sources()) {
            const QString path = folder + source->coverFileName();
            if (source->coverFileName().isEmpty() || !isPlain(path) || QFileInfo(path).size() > maxCoverFile)
                continue;
            WatchedFile cover(path);
            if (!cover.open(QIODevice::ReadOnly)) {
                certain = false;
                continue;
            }
            const QImage image = decode(cover.readAll());
            if (!image.isNull())
                return image;
            certain = certain && !cover.failed;
        }
    }
    return {};
}

void CoverLoader::trim(const QString &cacheFolder, qint64 maximum)
{
    // Solo lo que tiene la forma de lo que guarda el programa, «ab/ab0123456789cdef-720.jpg»: si alguien dice
    // que la caché es una carpeta con fotos, las fotos no se tocan.
    static const QRegularExpression folderName(QStringLiteral("^[0-9a-f]{2}$"));
    static const QRegularExpression fileName(QStringLiteral("^[0-9a-f]{16}(-720)?\\.jpg$"));
    QFileInfoList files;
    qint64 total = 0;
    const QFileInfoList folders = QDir(cacheFolder).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo &folder : folders) {
        if (!folderName.match(folder.fileName()).hasMatch())
            continue;
        const QFileInfoList inside = QDir(folder.filePath()).entryInfoList(QDir::Files | QDir::NoSymLinks);
        for (const QFileInfo &file : inside) {
            if (!fileName.match(file.fileName()).hasMatch() || !file.fileName().startsWith(folder.fileName()))
                continue;
            files << file;
            total += file.size();
        }
    }
    if (total <= maximum)
        return;
    std::sort(files.begin(), files.end(),
        [](const QFileInfo &a, const QFileInfo &b) { return a.lastModified() < b.lastModified(); });
    for (const QFileInfo &file : std::as_const(files)) {
        if (total <= maximum)
            break;
        if (QFile::remove(file.filePath()))
            total -= file.size();
    }
}

} // namespace libros::covers
