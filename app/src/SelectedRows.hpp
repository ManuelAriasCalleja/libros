// Las filas elegidas de una lista.
#pragma once

#include <QAbstractItemModel>
#include <QItemSelectionModel>
#include <QList>

#include <vector>

namespace libros {

// Lo mismo que `QItemSelectionModel::selectedRows`, por tramos: aquella mira una a una si están elegidas todas sus
// celdas, y con todos los libros elegidos se nota en cada pulsación.
inline QList<int> selectedRowsOf(const QItemSelectionModel *selection)
{
    QList<int> rows;
    const QAbstractItemModel *model = selection->model();
    if (!model)
        return rows;
    const int lastColumn = model->columnCount() - 1;
    std::vector<bool> seen(size_t(model->rowCount()));
    const QItemSelection ranges = selection->selection();
    for (const QItemSelectionRange &range : ranges) {
        if (!range.isValid() || range.left() > 0 || range.right() < lastColumn)
            continue;
        for (int row = range.top(); row <= range.bottom(); ++row) {
            if (!seen[size_t(row)])
                rows.append(row);
            seen[size_t(row)] = true;
        }
    }
    return rows;
}

} // namespace libros
