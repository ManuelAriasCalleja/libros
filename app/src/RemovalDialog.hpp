// Lo que tienen en común los diálogos que quitan ficheros: se elige en una lista, se pregunta, se quitan, y se dice
// cuáles se han quedado y por qué. Qué se puede elegir, y cómo, lo pone cada uno.
#pragma once

#include "libros/Library.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>

#include <functional>

namespace libros {

// «1,5 MB»
QString sizeText(qint64 bytes);

class RemovalDialog : public QDialog {
    Q_OBJECT

public:
    // Pregunta antes de quitar nada.
    std::function<bool(const QString &text, const QString &button)> confirm;

    // Mientras se quitan, cerrar es parar: el diálogo se queda para decir qué se ha quitado.
    void reject() override;

    bool isFinished() const { return stage_ == Stage::Finished; }
    QPushButton *removeButton() const { return remove_; }
    QPushButton *closeButton() const { return close_; }
    QListWidget *keptList() const { return kept_; }
    QString text() const { return text_->text(); }

protected:
    RemovalDialog(Library &library, QWidget *parent);

    // Pregunta y, si el usuario quiere, los quita. `details`, lo que haya que añadir a la pregunta.
    void start(const QList<Discard> &discards, const QString &details = {});

    QLabel *text_;
    QWidget *choices_; // lo de elegir: se esconde al empezar
    QDialogButtonBox *buttons_;
    QPushButton *remove_;
    QPushButton *close_;

private:
    enum class Stage { Choosing, Working, Finished };

    void showProgress(const CleanupProgress &progress);
    void finish(const CleanupSummary &summary);
    QString reasonText(KeptFile::Reason reason) const;

    Library &library_;
    Stage stage_ = Stage::Choosing;
    QProgressBar *progress_;
    QListWidget *kept_;
};

} // namespace libros
