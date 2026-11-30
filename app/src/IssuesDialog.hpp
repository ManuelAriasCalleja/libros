// Los libros que no se han podido leer, o que tienen algún problema (E-8, I-5).
#pragma once

#include "libros/Store.hpp"

#include <QDialog>
#include <QPushButton>
#include <QTableWidget>

namespace libros {

class IssuesDialog : public QDialog {
    Q_OBJECT

public:
    explicit IssuesDialog(const QList<Issue> &issues, QWidget *parent = nullptr);

    QTableWidget *table() const { return table_; }

signals:
    void showRequested(qint64 fileId);

private:
    QTableWidget *table_;
};

} // namespace libros
