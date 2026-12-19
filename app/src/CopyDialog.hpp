// Copiar libros al eReader: se elige cuál, se ve cómo va y se dice qué ha pasado, todo en el
// mismo diálogo.
#pragma once

#include "libros/Library.hpp"

#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>

namespace libros {

class CopyDialog : public QDialog {
    Q_OBJECT

public:
    // Hace falta al menos un eReader.
    CopyDialog(Library &library, const QList<Device> &devices, const QList<qint64> &workIds,
        QWidget *parent = nullptr);

    // Mientras se copia, cerrar es parar: el diálogo se queda para decir qué se ha copiado.
    void reject() override;

    bool isFinished() const { return stage_ == Stage::Finished; }
    QComboBox *devicesBox() const { return devicesBox_; }
    QPushButton *copyButton() const { return copy_; }
    QPushButton *closeButton() const { return close_; }
    QString resultText() const { return text_->text(); }
    QListWidget *skippedList() const { return skipped_; }

private:
    enum class Stage { Choosing, Copying, Finished };

    void updateNote();
    void fit();
    void start();
    void showProgress(const CopyProgress &progress);
    void finish(const CopySummary &summary);
    QString stopText(const CopySummary &summary) const;
    QString reasonText(const SkippedBook &book) const;

    Library &library_;
    QList<Device> devices_;
    QList<qint64> workIds_;
    Device device_; // el elegido
    Stage stage_ = Stage::Choosing;
    QLabel *text_;
    QComboBox *devicesBox_;
    QLabel *note_;
    QProgressBar *progress_;
    QListWidget *skipped_;
    QPushButton *copy_;
    QPushButton *close_;
};

} // namespace libros
