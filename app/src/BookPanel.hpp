// La ficha del libro (I-3).
#pragma once

#include "VerticalScrollArea.hpp"
#include "libros/Library.hpp"
#include "libros/covers/CoverLoader.hpp"

#include <QComboBox>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>

namespace libros {

class CoverWidget;

class BookPanel : public VerticalScrollArea {
    Q_OBJECT

public:
    BookPanel(covers::CoverLoader &covers, QWidget *parent = nullptr);

    void showBook(const BookView &book);
    // Con varios elegidos no hay ficha: se dice cuántos son y qué se puede hacer con ellos.
    void showSelection(int count);
    void clear();
    // Lo que enseña ya no es lo elegido, y lo que hay que enseñar no ha llegado: no se puede usar.
    void setWaiting();
    bool isShowingSelection() const { return selectionCount_ > 1; }
    const std::optional<BookView> &book() const { return book_; }
    qint64 workId() const { return book_ ? book_->workId : 0; }
    // El fichero que abriría el botón «Abrir»; 0 si no hay ninguno.
    qint64 selectedFile() const;
    void retranslate();

    QPushButton *openButton() const { return open_; }
    QPushButton *folderButton() const { return folder_; }
    QPushButton *editButton() const { return edit_; }
    QPushButton *copyButton() const { return copy_; }
    QPushButton *selectionCopyButton() const { return selectionCopy_; }
    QPushButton *selectionEditButton() const { return selectionEdit_; }
    QPushButton *selectionGroupButton() const { return selectionGroup_; }
    QString titleText() const { return book_ ? book_->title : QString(); }
    QComboBox *filesBox() const { return files_; }

signals:
    void openRequested(qint64 fileId, libros::OpenMode mode);
    void authorClicked(const libros::NamedRef &author);
    void seriesClicked(const libros::NamedRef &series);
    void tagClicked(const libros::NamedRef &tag);
    void copyRequested();
    void editRequested();
    void groupRequested();
    void confirmRequested();
    void resetRequested();
    void splitRequested();
    void duplicatesRequested(const QList<qint64> &workIds);

private:
    void onLink(const QString &link);
    QString details() const;

    covers::CoverLoader &covers_;
    quint64 coverKey_ = 0; // de la portada pedida
    std::optional<BookView> book_;
    QLabel *hint_;
    QWidget *content_;
    CoverWidget *cover_;
    QLabel *title_;
    QLabel *authors_;
    QPushButton *open_;
    QPushButton *folder_;
    QPushButton *copy_;
    QPushButton *edit_;
    QWidget *selection_;
    QLabel *selectionText_;
    QPushButton *selectionCopy_;
    QPushButton *selectionEdit_;
    QPushButton *selectionGroup_;
    int selectionCount_ = 0;
    QLabel *fileLabel_;
    QComboBox *files_;
    QLabel *details_;
    QLabel *description_;
};

} // namespace libros
