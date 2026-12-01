// Los libros que no se han podido leer, o que tienen algún problema (E-8, I-5).
#pragma once

#include "libros/Store.hpp"

#include <QAbstractTableModel>
#include <QDialog>
#include <QPushButton>
#include <QTableView>

namespace libros {

// Puede haber decenas de miles: cada celda se prepara al pintarla.
class IssuesModel : public QAbstractTableModel {
    Q_OBJECT

public:
    IssuesModel(const QList<Issue> &issues, QObject *parent);

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    qint64 fileAt(int row) const;

private:
    QList<Issue> issues_;
};

class IssuesDialog : public QDialog {
    Q_OBJECT

public:
    explicit IssuesDialog(const QList<Issue> &issues, QWidget *parent = nullptr);

    QTableView *table() const { return table_; }
    IssuesModel *model() const { return model_; }

signals:
    void showRequested(qint64 fileId);

private:
    IssuesModel *model_;
    QTableView *table_;
};

} // namespace libros
