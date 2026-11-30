// Las preferencias (I-9): todo tiene un valor que sirve sin tocarlo.
#pragma once

#include <QComboBox>
#include <QDialog>
#include <QSpinBox>

namespace libros {

class PreferencesDialog : public QDialog {
    Q_OBJECT

public:
    PreferencesDialog(const QString &language, int fontSize, QWidget *parent = nullptr);

    QString language() const { return language_->currentData().toString(); }
    int fontSize() const; // 0: el del sistema

private:
    QComboBox *language_;
    QSpinBox *font_;
};

} // namespace libros
