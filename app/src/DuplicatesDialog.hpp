// Los libros que parecen repetidos (M-6): se agrupan los que el usuario diga, o se quita lo que sobra de ellos.
#pragma once

#include "libros/Library.hpp"

#include <QAbstractItemModel>
#include <QDialog>
#include <QHash>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QTimer>
#include <QTreeView>

namespace libros {

// Los grupos, con una casilla cada uno, y dentro sus libros. Los datos de los libros se piden
// cuando se van a ver.
class DuplicatesModel : public QAbstractItemModel {
    Q_OBJECT

public:
    DuplicatesModel(Library &library, const QList<DuplicateGroup> &groups, QObject *parent = nullptr);

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role) override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

    QList<QList<qint64>> checkedGroups() const;
    int checkedCount() const { return int(checked_.size()); }
    void setAllChecked(bool on);
    // El grupo de una fila, o del grupo al que pertenece.
    int groupOf(const QModelIndex &index) const;
    const DuplicateGroup &group(int row) const { return groups_[row]; }
    qint64 workAt(const QModelIndex &index) const;
    void removeGroup(int row);

signals:
    void checksChanged();
    void loaded(); // han llegado datos de libros: hay que volver a pintar

private:
    Library &library_;
    QList<DuplicateGroup> groups_;
    QSet<int> checked_;
    QHash<qint64, SearchRow> rows_;
    mutable QSet<qint64> requested_;
    mutable QList<qint64> wanted_;
    mutable QTimer timer_;
};

class DuplicatesDialog : public QDialog {
    Q_OBJECT

public:
    DuplicatesDialog(Library &library, const QList<DuplicateGroup> &groups, QWidget *parent = nullptr);

    DuplicatesModel *model() const { return model_; }
    QTreeView *view() const { return view_; }
    QPushButton *groupButton() const { return group_; }
    QPushButton *rejectButton() const { return reject_; }
    QPushButton *cleanupButton() const { return cleanup_; }

signals:
    void groupRequested(const QList<QList<qint64>> &groups);
    void rejectRequested(const QList<QList<qint64>> &groups);
    // Elegir qué sobra de esos: se hace en otro diálogo, y este se cierra.
    void cleanupRequested(const QList<QList<qint64>> &groups);
    void showRequested(qint64 workId);

private:
    void update();

    DuplicatesModel *model_;
    QTreeView *view_;
    QLabel *text_;
    QPushButton *group_;
    QPushButton *reject_;
    QPushButton *cleanup_;
};

} // namespace libros
