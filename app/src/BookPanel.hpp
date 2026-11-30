// La ficha del libro (I-3).
#pragma once

#include "libros/Library.hpp"
#include "libros/covers/CoverLoader.hpp"

#include <QComboBox>
#include <QLabel>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>

namespace libros {

class CoverWidget;

class BookPanel : public QScrollArea {
    Q_OBJECT

public:
    BookPanel(covers::CoverLoader &covers, QWidget *parent = nullptr);

    void showBook(const BookView &book);
    void clear();
    qint64 workId() const { return book_ ? book_->workId : 0; }
    // El fichero que abriría el botón «Abrir»; 0 si no hay ninguno.
    qint64 selectedFile() const;
    void retranslate();

    QPushButton *openButton() const { return open_; }
    QPushButton *folderButton() const { return folder_; }
    QString titleText() const { return title_->text(); }

signals:
    void openRequested(qint64 fileId, libros::OpenMode mode);
    void authorClicked(const libros::NamedRef &author);
    void seriesClicked(const libros::NamedRef &series);
    void tagClicked(const libros::NamedRef &tag);

private:
    void onLink(const QString &link);
    QString details() const;

    covers::CoverLoader &covers_;
    std::optional<BookView> book_;
    QLabel *hint_;
    QWidget *content_;
    CoverWidget *cover_;
    QLabel *title_;
    QLabel *authors_;
    QPushButton *open_;
    QPushButton *folder_;
    QLabel *fileLabel_;
    QComboBox *files_;
    QLabel *details_;
    QLabel *description_;
};

} // namespace libros
