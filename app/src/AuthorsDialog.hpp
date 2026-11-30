// Los autores (M-5): unir los que son la misma persona y corregir nombres.
#pragma once

#include "libros/Edit.hpp"

#include <QAbstractTableModel>
#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableView>

#include <functional>

namespace libros {

class AuthorsModel : public QAbstractTableModel {
    Q_OBJECT

public:
    using QAbstractTableModel::QAbstractTableModel;

    void setAuthors(const QList<AuthorInfo> &authors, const QList<QList<qint64>> &similar);
    // Los que contienen todas las palabras de `text`; con `onlySimilar`, solo los que se
    // parecen a otro, juntos con él.
    void setFilter(const QString &text, bool onlySimilar);
    const AuthorInfo &author(int row) const { return authors_[shown_[row].first]; }
    // El grupo de parecidos de una fila; -1 si se están viendo todos.
    int groupAt(int row) const { return shown_[row].second; }

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    QList<AuthorInfo> authors_;
    QStringList keys_;
    QList<QList<int>> similar_;
    QList<std::pair<int, int>> shown_; // autor y grupo de parecidos (-1 si se ven todos)
    QString text_;
    bool onlySimilar_ = false;
};

class AuthorsDialog : public QDialog {
    Q_OBJECT

public:
    explicit AuthorsDialog(QWidget *parent = nullptr);

    void setAuthors(const QList<AuthorInfo> &authors, const QList<QList<qint64>> &similar);

    // Para las pruebas: elegir el nombre que se queda, y pedir uno nuevo. Vacío, cancelar.
    std::function<QString(const QStringList &names, const QString &best)> askName;

    AuthorsModel *model() const { return model_; }
    QTableView *view() const { return view_; }
    QLineEdit *searchBox() const { return search_; }
    QCheckBox *similarBox() const { return similar_; }
    QPushButton *mergeButton() const { return merge_; }
    QPushButton *renameButton() const { return rename_; }

signals:
    // `name`, si no es vacío, es el nombre nuevo que tiene que quedar.
    void mergeRequested(qint64 into, const QList<qint64> &others, const QString &name);
    void renameRequested(qint64 id, const QString &name);
    void showRequested(const libros::AuthorInfo &author);

private:
    QList<AuthorInfo> selected() const;
    void updateButtons();
    void mergeSelected();
    void renameSelected();

    AuthorsModel *model_;
    QTableView *view_;
    QLineEdit *search_;
    QCheckBox *similar_;
    QPushButton *merge_;
    QPushButton *rename_;
    QPushButton *show_;
};

} // namespace libros
