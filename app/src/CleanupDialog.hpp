// Quitar lo que sobra de los libros repetidos: se eligen las reglas, se ve en una lista qué se quitaría y qué se
// queda, y se quita, todo en el mismo diálogo.
#pragma once

#include "RemovalDialog.hpp"

#include <QAbstractItemModel>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QListWidget>
#include <QSet>
#include <QTreeView>

namespace libros {

// Los libros a los que les sobra algún fichero, con una casilla cada uno, y dentro todos sus ficheros.
class CleanupModel : public QAbstractItemModel {
    Q_OBJECT

public:
    enum Column { NameColumn, ActionColumn, FormatColumn, SizeColumn, CoverColumn, FolderColumn, ColumnCount };

    explicit CleanupModel(const QList<RepeatedBook> &books, QObject *parent = nullptr);

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role) override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

    void setRules(const CleanupRules &rules);
    // Lo que sobra de los libros marcados. Los que se desmarcan siguen así aunque cambien las reglas.
    QList<Discard> discards() const;
    qint64 bytes() const; // lo que ocupa

signals:
    void discardsChanged();

private:
    struct Row {
        qsizetype book;
        QList<Discard> discards;
    };
    QString actionText(const RepeatedBook &book, const RepeatedFile &file, const Discard *discard) const;

    QList<RepeatedBook> books_;
    QList<Row> rows_;
    QSet<qsizetype> unchecked_; // por su número en `books_`
};

class CleanupDialog : public RemovalDialog {
    Q_OBJECT

public:
    CleanupDialog(Library &library, const QList<RepeatedBook> &books, QWidget *parent = nullptr);

    CleanupModel *model() const { return model_; }
    QCheckBox *identicalBox() const { return identical_; }
    QCheckBox *sameFormatBox() const { return sameFormat_; }
    QComboBox *keepBox() const { return keep_; }
    QCheckBox *formatsBox() const { return otherFormats_; }
    QListWidget *formatList() const { return formats_; }
    QCheckBox *externalBox() const { return external_; }
    QString summaryText() const { return summary_->text(); }

private:
    CleanupRules rules() const;
    void applyRules();
    void updateSummary();

    CleanupModel *model_;
    QCheckBox *identical_;
    QCheckBox *sameFormat_;
    QComboBox *keep_;
    QCheckBox *otherFormats_;
    QListWidget *formats_;
    QCheckBox *external_;
    QTreeView *view_;
    QLabel *summary_;
};

} // namespace libros
