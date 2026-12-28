// Lo que está haciendo el programa, abajo en la ventana: el progreso del escaneo y, al
// acabar, lo que haya que decir.
#pragma once

#include "libros/Scanner.hpp"

#include <QBoxLayout>
#include <QElapsedTimer>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QWidget>

#include <optional>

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
    // Con la letra algo mayor que la del resto: es lo que más cuesta leer, y hay quien ve mal.
    void setBaseFont(const QFont &font);

    // Sin contar con que quepa todo en una línea: si no, los avisos ensancharían la ventana.
    QSize minimumSizeHint() const override;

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

protected:
    bool event(QEvent *event) override;

private:
    void updateIssues();
    // Los avisos, al lado de lo demás si caben, y si no debajo.
    void arrange();

    QBoxLayout *rows_;
    QBoxLayout *notices_;
    QWidget *work_;
    QWidget *noticesBox_;

    QLabel *count_;
    QLabel *message_;
    QLabel *undo_;
    QLabel *duplicatesLabel_;
    QLabel *issuesLabel_;
    QProgressBar *progress_;
    QPushButton *stop_;
    qint64 issues_ = 0;
    int duplicates_ = 0;
    bool scanning_ = false;
    // Lo que ha pasado al buscar libros: lo que va, y lo que dice la barra, por si cambia el idioma.
    struct Outcome {
        qint64 added = 0;
        qint64 missing = 0;
        QStringList busy;
        QStringList unavailable;
        bool cancelled = false;
    };
    QString outcomeText() const;
    Outcome current_;
    std::optional<Outcome> outcome_;
};

} // namespace libros
