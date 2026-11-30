#include "libros/covers/CoverLoader.hpp"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>

namespace libros::covers {

namespace {

constexpr size_t maxPending = 200;
constexpr qint64 maxCoverFile = 32 * 1024 * 1024;
// Una imagen más grande que esto no es una portada, y decodificarla llenaría la memoria.
constexpr int maxSide = 20000;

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
    QByteArray copy = data;
    QBuffer buffer(&copy);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, format);
    reader.setAutoDetectImageFormat(false);
    const QSize size = reader.size();
    if (size.isValid() && (size.width() > maxSide || size.height() > maxSide))
        return {};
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
    return image.width() >= 20 && image.height() >= 20 ? image : QImage();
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

QString CoverLoader::cachePath(const FileLocation &file) const
{
    const QString name = QStringLiteral("%1").arg(file.coverKey, 16, 16, QLatin1Char('0'));
    return folder_ + QLatin1Char('/') + name.left(2) + QLatin1Char('/') + name + QStringLiteral(".jpg");
}

QImage CoverLoader::load(const FileLocation &file) const
{
    // Sin huella no se sabe si la portada guardada es de este libro.
    const QString cached = file.coverKey ? cachePath(file) : QString();
    if (!cached.isEmpty() && QFileInfo::exists(cached)) {
        QImage image;
        // Un fichero vacío es que ya se miró y no tenía portada.
        if (QFileInfo(cached).size() == 0 || image.load(cached, "JPEG"))
            return image;
    }
    bool certain = true;
    const QImage image = extract(file, certain);
    if (!cached.isEmpty() && certain) {
        QDir().mkpath(QFileInfo(cached).absolutePath());
        QSaveFile out(cached);
        if (out.open(QIODevice::WriteOnly)) {
            // El JPEG no tiene transparencia: sin fondo, saldría negra.
            if (!image.isNull()) {
                QImage opaque(image.size(), QImage::Format_RGB32);
                opaque.fill(Qt::white);
                QPainter(&opaque).drawImage(0, 0, image);
                opaque.save(&out, "JPEG", 82);
            }
            out.commit();
        }
    }
    return image;
}

QImage CoverLoader::extract(const FileLocation &file, bool &certain) const
{
    if (const FormatReader *reader = readers_->byFormat(file.format)) {
        QFile device(file.path);
        if (device.open(QIODevice::ReadOnly)) {
            const QImage image = decode(reader->cover(device, file.coverPath));
            if (!image.isNull())
                return image;
        } else {
            certain = false; // quizá el disco no está: no se apunta que no tiene portada
        }
    }
    if (file.external) {
        const QString folder = file.path.left(file.path.lastIndexOf(QLatin1Char('/')) + 1);
        for (const auto &source : readers_->sources()) {
            if (source->coverFileName().isEmpty())
                continue;
            QFile cover(folder + source->coverFileName());
            if (cover.size() > maxCoverFile || !cover.open(QIODevice::ReadOnly))
                continue;
            const QImage image = decode(cover.readAll());
            if (!image.isNull())
                return image;
        }
    }
    return {};
}

void CoverLoader::trim(const QString &cacheFolder, qint64 maximum)
{
    QFileInfoList files;
    qint64 total = 0;
    QDirIterator it(cacheFolder, { QStringLiteral("*.jpg") }, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        files << it.fileInfo();
        total += it.fileInfo().size();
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
