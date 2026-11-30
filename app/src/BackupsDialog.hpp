// Las copias de seguridad del catálogo, para recuperar una.
#pragma once

#include "libros/Backups.hpp"

#include <QDialog>
#include <QPushButton>
#include <QTableWidget>

namespace libros {

class BackupsDialog : public QDialog {
    Q_OBJECT

public:
    explicit BackupsDialog(const QList<Backup> &backups, QWidget *parent = nullptr);

    QTableWidget *table() const { return table_; }
    QPushButton *restoreButton() const { return restore_; }

signals:
    void restoreRequested(const libros::Backup &backup);

private:
    QList<Backup> backups_;
    QTableWidget *table_;
    QPushButton *restore_;
};

} // namespace libros
