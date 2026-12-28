#include "BookModel.hpp"

#include "libros/Values.hpp"

#include "LanguageNames.hpp"
#include "PlainText.hpp"

#include <algorithm>

namespace libros {

namespace {
constexpr int block = 60;                     // cuántos libros se piden de una vez
constexpr int pixmapCache = 96 * 1024 * 1024; // octetos de portadas en memoria
constexpr qsizetype maxRows = 20'000;         // libros con los datos en memoria
} // namespace

BookModel::BookModel(Library &library, covers::CoverLoader &covers, QObject *parent)
    : QAbstractTableModel(parent)
    , library_(library)
    , covers_(covers)
    , pixmaps_(pixmapCache)
{
    wantedTimer_.setSingleShot(true);
    wantedTimer_.setInterval(0);
    connect(&wantedTimer_, &QTimer::timeout, this, &BookModel::requestWanted);
    connect(&library_, &Library::rowsReady, this, &BookModel::onRows);
    connect(&covers_, &covers::CoverLoader::ready, this, &BookModel::onCover);
    connect(&covers_, &covers::CoverLoader::dropped, this, [this](qint64 id) { coverRequested_.remove(id); });
}

void BookModel::setResults(const QList<qint64> &workIds)
{
    if (workIds == ids_)
        return;
    beginResetModel();
    ids_ = workIds;
    rowOf_.clear();
    rowOf_.reserve(ids_.size());
    for (qsizetype i = 0; i < ids_.size(); ++i)
        rowOf_.insert(ids_[i], int(i));
    if (rows_.size() > maxRows) {
        rows_.clear();
        requested_.clear();
        asked_.clear();
    }
    endResetModel();
}

void BookModel::setCoverHeight(int height)
{
    // Unos pocos tamaños, para no volver a pedirlas con cada paso del deslizador. Por encima, la miniatura entera: si
    // se guardaran todas así, las de una pantalla grande no cabrían en `pixmapCache`.
    constexpr int heights[] { 90, 180, 360, 540 };
    const auto *fits = std::find_if(std::begin(heights), std::end(heights), [&](int h) { return h >= height; });
    const int wanted = fits == std::end(heights) ? 0 : *fits;
    if (wanted == coverHeight_)
        return;
    coverHeight_ = wanted;
    pixmaps_.clear();
    coverRequested_.clear();
    if (!ids_.isEmpty())
        emit dataChanged(index(0, 0), index(int(ids_.size()) - 1, 0), { CoverRole });
}

const QPixmap *BookModel::coverOf(const SearchRow &row) const
{
    const Cover *cover = pixmaps_.object(row.workId);
    return cover && cover->key == row.file.coverKey ? &cover->pixmap : nullptr;
}

bool BookModel::hasNoCover(const SearchRow &row) const
{
    const auto it = withoutCover_.constFind(row.workId);
    return it != withoutCover_.constEnd() && *it == row.file.coverKey;
}

void BookModel::invalidate()
{
    rows_.clear();
    requested_.clear();
    asked_.clear();
    withoutCover_.clear();
    coverRequested_.clear();
    if (!ids_.isEmpty())
        emit dataChanged(index(0, 0), index(int(ids_.size()) - 1, ColumnCount - 1));
}

int BookModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(ids_.size()); }

int BookModel::columnCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(ColumnCount); }

const SearchRow *BookModel::rowAt(int row) const
{
    const auto it = rows_.constFind(ids_[row]);
    if (it != rows_.constEnd())
        return &*it;
    if (!requested_.contains(ids_[row])) {
        wanted_.append(row);
        wantedTimer_.start();
    }
    return nullptr;
}

// Todo lo que se ha echado en falta al pintar se pide junto, con sus vecinos.
void BookModel::requestWanted()
{
    QList<qint64> ask;
    for (const qint64 row : std::as_const(wanted_)) {
        const qint64 from = std::max<qint64>(0, row / block * block);
        const qint64 to = std::min<qint64>(ids_.size(), from + block);
        for (qint64 i = from; i < to; ++i) {
            if (!rows_.contains(ids_[i]) && !requested_.contains(ids_[i])) {
                requested_.insert(ids_[i]);
                ask.append(ids_[i]);
            }
        }
    }
    wanted_.clear();
    if (!ask.isEmpty())
        asked_.insert(library_.loadRows(ask));
}

void BookModel::onRows(const QList<SearchRow> &rows, quint64 request)
{
    if (!asked_.remove(request))
        return;
    int first = -1;
    int last = -1;
    for (const SearchRow &row : rows) {
        rows_.insert(row.workId, row);
        const int at = rowOf(row.workId);
        if (at < 0)
            continue;
        first = first < 0 ? at : std::min(first, at);
        last = std::max(last, at);
    }
    if (first >= 0)
        emit dataChanged(index(first, 0), index(last, ColumnCount - 1));
}

void BookModel::onCover(qint64 workId, const QImage &image)
{
    const auto requested = coverRequested_.constFind(workId);
    if (requested == coverRequested_.constEnd())
        return;
    const quint64 key = *requested;
    coverRequested_.erase(requested);
    if (image.isNull()) {
        withoutCover_.insert(workId, key);
    } else {
        const QImage shown = coverHeight_ > 0 && image.height() > coverHeight_
            ? image.scaledToHeight(coverHeight_, Qt::SmoothTransformation)
            : image;
        pixmaps_.insert(workId, new Cover { key, QPixmap::fromImage(shown) }, int(shown.sizeInBytes()));
    }
    if (const int row = rowOf(workId); row >= 0)
        emit dataChanged(index(row, 0), index(row, 0), { CoverRole });
}

QVariant BookModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= ids_.size())
        return {};
    const qint64 id = ids_[index.row()];
    if (role == WorkIdRole)
        return id;
    const SearchRow *row = rowAt(index.row());
    if (!row)
        return role == CoverPendingRole ? QVariant(true) : QVariant();

    switch (role) {
    case CoverRole:
        if (const QPixmap *pixmap = coverOf(*row))
            return *pixmap;
        if (!hasNoCover(*row) && coverRequested_.value(id, ~row->file.coverKey) != row->file.coverKey) {
            coverRequested_.insert(id, row->file.coverKey);
            covers_.request(id, row->file);
        }
        return {};
    case CoverPendingRole:
        return !hasNoCover(*row) && !coverOf(*row);
    case TitleRole:
        return row->title;
    case AuthorRole:
        return row->authors;
    case Qt::AccessibleTextRole:
        return row->authors.isEmpty() ? row->title : tr("%1, de %2").arg(row->title, row->authors);
    case Qt::ToolTipRole: {
        QString text = row->title;
        if (!row->authors.isEmpty())
            text += QLatin1Char('\n') + row->authors;
        return plainToolTip(text + QLatin1Char('\n') + row->location);
    }
    case Qt::DisplayRole:
        break;
    default:
        return {};
    }

    switch (index.column()) {
    case TitleColumn:
        return row->title;
    case AuthorColumn:
        return row->authors;
    case SeriesColumn:
        return row->seriesIndex && !row->series.isEmpty()
            ? QStringLiteral("%1 %2").arg(row->series, plainNumber(*row->seriesIndex))
            : row->series;
    case FormatColumn:
        return formatName(row->formats);
    case LocationColumn:
        return row->copies > 1 ? tr("%1 y %Ln sitio(s) más", nullptr, row->copies - 1).arg(row->location)
                               : row->location;
    default:
        return {};
    }
}

QVariant BookModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    switch (section) {
    case TitleColumn:
        return tr("Título");
    case AuthorColumn:
        return tr("Autor");
    case SeriesColumn:
        return tr("Serie");
    case FormatColumn:
        return tr("Formato");
    case LocationColumn:
        return tr("Dónde está");
    default:
        return {};
    }
}

} // namespace libros
