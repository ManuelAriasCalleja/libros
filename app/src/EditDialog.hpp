// Corregir los datos de uno o de varios libros (M-4).
#pragma once

#include "libros/Edit.hpp"
#include "libros/Store.hpp"

#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QHash>
#include <QPushButton>

#include <functional>

class QFormLayout;

namespace libros {

class EditDialog : public QDialog {
    Q_OBJECT

public:
    // `languages`, los que ya hay en el catálogo, para elegir entre ellos.
    EditDialog(const QList<BookView> &books, const QStringList &languages, QWidget *parent = nullptr);

    // Solo lo que se ha cambiado.
    BookEdit edit() const;
    QList<qint64> workIds() const;
    bool isSingle() const { return books_.size() == 1; }

    QLineEdit *titleEdit() const { return title_; }
    QLineEdit *authorsEdit() const { return authors_; }
    QLineEdit *seriesEdit() const { return series_; }
    QLineEdit *indexEdit() const { return index_; }
    QComboBox *languageBox() const { return language_; }
    QLineEdit *publisherEdit() const { return publisher_; }
    QLineEdit *dateEdit() const { return date_; }
    QLineEdit *isbnEdit() const { return isbn_; }
    QLineEdit *tagsEdit() const { return tags_; }
    QLineEdit *removeTagsEdit() const { return removeTags_; }
    QLabel *problemLabel() const { return problem_; }
    QPushButton *resetButton() const { return reset_; }

    void accept() override;

signals:
    void resetRequested(const QList<qint64> &workIds);

private:
    // Lo que se enseña al abrir: si luego es igual, no se ha tocado. Con varios libros que no
    // coinciden, la casilla está vacía y `mixed` lo dice.
    struct Initial {
        QString text;
        bool mixed = false;
    };
    QLineEdit *addLine(const QString &label, const Initial &initial);
    Initial common(const std::function<QString(const BookView &)> &value) const;
    QString problem() const;

    QList<BookView> books_;
    QFormLayout *form_;
    QLineEdit *title_ = nullptr;
    QLineEdit *authors_ = nullptr;
    QLineEdit *series_ = nullptr;
    QLineEdit *index_ = nullptr;
    QComboBox *language_ = nullptr;
    QLineEdit *publisher_ = nullptr;
    QLineEdit *date_ = nullptr;
    QLineEdit *isbn_ = nullptr;
    QLineEdit *tags_ = nullptr;
    QLineEdit *removeTags_ = nullptr;
    QPlainTextEdit *description_ = nullptr;
    QLabel *problem_ = nullptr;
    QPushButton *reset_ = nullptr;
    QHash<const QWidget *, Initial> initial_;
    QString initialDescription_;
    QString initialLanguage_;
    bool mixedLanguage_ = false;
};

} // namespace libros
