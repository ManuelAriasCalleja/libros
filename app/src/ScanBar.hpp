// Lo que está haciendo el programa, abajo en la ventana: el progreso del escaneo y, al
// acabar, lo que haya que decir.
#pragma once

#include "libros/Scanner.hpp"

#include <QElapsedTimer>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QWidget>

namespace libros {

class ScanBar : public QWidget {
    Q_OBJECT

public:
    explicit ScanBar(QWidget *parent = nullptr);

    void setCount(const QString &text);
    void start(const QString &collection);
    void progress(const QString &collection, const ScanProgress &progress);
    void done(const QString &collection, const ScanSummary &summary);
    // No queda nada por escanear: se dice el resultado de todo.
    void finish(qint64 issues);
    void setIssues(qint64 issues);
    void showMessage(const QString &text);
    // Lo que se acaba de hacer, o de deshacer, con un enlace para lo contrario.
    enum class Link { None, Undo, Redo };
    void showChange(const QString &text, Link link);
    // Cuántos libros parecen repetidos; 0, nada que decir.
    void setDuplicates(int groups);
    void retranslate();

    QString messageText() const { return message_->text(); }
    QLabel *undoLabel() const { return undo_; }
    QLabel *duplicatesLabel() const { return duplicatesLabel_; }
    QPushButton *stopButton() const { return stop_; }

signals:
    void stopRequested();
    void issuesRequested();
    void duplicatesRequested();
    void undoRequested();
    void redoRequested();

private:
    void updateIssues();

    QLabel *count_;
    QLabel *message_;
    QLabel *undo_;
    QLabel *duplicatesLabel_;
    QLabel *issuesLabel_;
    QProgressBar *progress_;
    QPushButton *stop_;
    qint64 issues_ = 0;
    int duplicates_ = 0;
    qint64 added_ = 0;
    qint64 missing_ = 0;
    QStringList busy_;
    bool cancelled_ = false;
    bool scanning_ = false;
    QStringList unavailable_;
};

} // namespace libros
