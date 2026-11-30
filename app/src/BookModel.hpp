// Los libros de la lista. Guarda el resultado entero de la búsqueda como una lista de números
// y pide los datos de cada libro, y su portada, solo cuando se van a ver: así da igual que
// haya cien o cien mil.
#pragma once

#include "libros/Library.hpp"
#include "libros/covers/CoverLoader.hpp"

#include <QAbstractTableModel>
#include <QCache>
#include <QHash>
#include <QPixmap>
#include <QSet>
#include <QTimer>

namespace libros {

class BookModel : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column { TitleColumn, AuthorColumn, SeriesColumn, FormatColumn, LocationColumn, ColumnCount };
    enum Role { WorkIdRole = Qt::UserRole + 1, CoverRole, CoverPendingRole, TitleRole, AuthorRole };

    BookModel(Library &library, covers::CoverLoader &covers, QObject *parent = nullptr);

    void setResults(const QList<qint64> &workIds);
    // Los datos pueden haber cambiado: se vuelven a pedir los que se estén viendo.
    void invalidate();
    qint64 workId(int row) const { return ids_.value(row); }
    const QList<qint64> &works() const { return ids_; }
    int rowOf(qint64 workId) const { return rowOf_.value(workId, -1); }

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    const SearchRow *rowAt(int row) const;
    void onRows(const QList<SearchRow> &rows);
    void onCover(qint64 workId, const QImage &image);
    void requestWanted();

    Library &library_;
    covers::CoverLoader &covers_;
    QList<qint64> ids_;
    QHash<qint64, int> rowOf_;
    QHash<qint64, SearchRow> rows_;
    mutable QSet<qint64> requested_;
    mutable QList<qint64> wanted_;
    mutable QTimer wantedTimer_;
    mutable QCache<qint64, QPixmap> pixmaps_;
    mutable QSet<qint64> coverRequested_;
    QSet<qint64> withoutCover_;
};

} // namespace libros
