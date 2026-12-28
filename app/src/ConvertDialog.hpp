// Convertir libros a EPUB: si falta Calibre se explica cómo instalarlo; si está, se elige dónde guardarlos, se ve
// cómo va y se dice qué ha pasado, todo en el mismo diálogo.
#pragma once

#include "libros/Library.hpp"

#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>

#include <functional>

namespace libros {

class ConvertDialog : public QDialog {
    Q_OBJECT

public:
    enum class Stage { Looking, Missing, Choosing, Converting, Finished };

    // `folders`: dónde se puede proponer guardarlos, lo preferido primero. `name`: cómo se llama la carpeta propia
    // que se hace dentro.
    ConvertDialog(Library &library, const QList<qint64> &workIds, const QStringList &folders, const QString &name,
        QWidget *parent = nullptr);

    // Mientras se convierte, cerrar es parar: el diálogo se queda para decir qué se ha hecho.
    void reject() override;

    // Para las pruebas, que no pueden contestar a un diálogo ni abren el navegador.
    std::function<QString(const QString &current)> askFolder;
    std::function<void(const QString &url)> openPage;

    Stage stage() const { return stage_; }
    QString folder() const { return folder_; }
    QString text() const { return text_->text(); }
    QString note() const { return note_->isHidden() ? QString() : note_->text(); }
    QLineEdit *commandBox() const { return command_; }
    QPushButton *copyCommandButton() const { return copyCommand_; }
    QPushButton *pageButton() const { return page_; }
    QPushButton *checkButton() const { return check_; }
    QPushButton *folderButton() const { return changeFolder_; }
    QPushButton *convertButton() const { return convert_; }
    QPushButton *joinButton() const { return join_; }
    QPushButton *showButton() const { return show_; }
    QPushButton *closeButton() const { return close_; }
    QListWidget *skippedList() const { return skipped_; }

signals:
    // Se ha guardado algo en ella: la próxima vez, la misma.
    void folderUsed(const QString &folder);
    void showRequested(const QString &file);

private:
    void look();
    void onConverter(bool installed, const ConversionPlace &place);
    void setStage(Stage stage);
    void showMissing();
    void showChoosing(const QString &warning = {});
    void chooseFolder();
    void start();
    void showProgress(const ConversionProgress &progress);
    void finish(const ConversionSummary &summary);
    void join();
    void onJoined(int joined, int asked);
    void fit();
    QString insideText(const QString &collection) const;
    QString stopText(const ConversionSummary &summary) const;
    QString reasonText(const UnconvertedBook &book) const;

    Library &library_;
    QList<qint64> workIds_;
    QStringList folders_;
    QString name_;
    QString folder_;
    QString made_; // uno de los convertidos
    QList<ConvertedCopy> copies_; // los que se pueden juntar con su original
    Stage stage_ = Stage::Looking;
    bool placing_ = false; // se ha elegido una carpeta y se está mirando si vale
    bool asked_ = false; // ya se ha dicho que falta, y se ha vuelto a mirar
    QLabel *text_;
    QLineEdit *command_;
    QPushButton *copyCommand_;
    QLabel *place_;
    QPushButton *changeFolder_;
    QLabel *note_;
    QProgressBar *progress_;
    QListWidget *skipped_;
    QPushButton *page_;
    QPushButton *check_;
    QPushButton *convert_;
    QPushButton *join_;
    QPushButton *show_;
    QPushButton *close_;
};

} // namespace libros
