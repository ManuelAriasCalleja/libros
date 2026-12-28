// Los libros que no se han podido leer, o que tienen algún problema (E-8, I-5), y quitar los que diga el usuario:
// todos los que tengan un mismo problema, o de uno en uno.
#pragma once

#include "RemovalDialog.hpp"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QMap>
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
    bool setData(const QModelIndex &index, const QVariant &value, int role) override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    qint64 fileAt(int row) const;

    // Los problemas de los que hay algún fichero que se pueda quitar, aunque sea de Calibre.
    QList<IssueType> removableTypes() const { return counts_.keys(); }
    // Cuántos se pueden marcar de los que tienen ese problema, y si lo están todos, algunos o ninguno.
    int checkableCount(IssueType type) const { return counts_.value(type).checkable; }
    int checkedCount(IssueType type) const { return counts_.value(type).checked; }
    Qt::CheckState stateOf(IssueType type) const;
    void setTypeChecked(IssueType type, bool checked);

    // Los de Calibre no se pueden marcar si no se dice aparte. Entonces se marcan los de los problemas que ya lo
    // estaban enteros.
    bool hasExternal() const;
    void setExternalAllowed(bool allowed);

    QList<Discard> discards() const; // los marcados
    qint64 bytes() const; // lo que ocupan

signals:
    void checksChanged();

private:
    struct Count {
        int checkable = 0;
        int checked = 0;
    };
    bool isCheckable(qsizetype row) const;
    void recount();
    void refreshChecks();

    QList<Issue> issues_;
    QList<bool> checked_;
    QMap<IssueType, Count> counts_;
    bool externalAllowed_ = false;
};

class IssuesDialog : public RemovalDialog {
    Q_OBJECT

public:
    IssuesDialog(Library &library, const QList<Issue> &issues, QWidget *parent = nullptr);

    QTableView *table() const { return table_; }
    IssuesModel *model() const { return model_; }
    QCheckBox *typeBox(IssueType type) const { return types_.value(type); } // nulo, si no hay ninguno
    QCheckBox *externalBox() const { return external_; }
    QString noteText() const { return note_->text(); }

signals:
    void showRequested(qint64 fileId);

private:
    void updateChecks();
    void askAndStart();

    IssuesModel *model_;
    QMap<IssueType, QCheckBox *> types_;
    QCheckBox *external_;
    QLabel *note_;
    QTableView *table_;
    QLabel *summary_;
};

} // namespace libros
