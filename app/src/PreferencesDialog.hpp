// Las preferencias (I-9): todo tiene un valor que sirve sin tocarlo.
#pragma once

#include "Viewers.hpp"

#include <QComboBox>
#include <QDialog>
#include <QMap>
#include <QSpinBox>

namespace libros {

// Un formato que abren varios programas, del más adecuado al menos, y el que ha elegido el usuario.
struct FormatViewers {
    QString format;
    QList<Viewer> viewers;
    QString chosen;
};

class PreferencesDialog : public QDialog {
    Q_OBJECT

public:
    PreferencesDialog(const QString &language, int fontSize, const QList<FormatViewers> &formats = {},
        QWidget *parent = nullptr);

    QString language() const { return language_->currentData().toString(); }
    int fontSize() const; // 0: el del sistema
    // El programa elegido para ese formato; vacío: el más adecuado.
    QString viewer(const QString &format) const;
    QComboBox *viewerBox(const QString &format) const { return viewers_.value(format); }

private:
    QWidget *makeViewers(const QList<FormatViewers> &formats);

    QComboBox *language_;
    QSpinBox *font_;
    QMap<QString, QComboBox *> viewers_;
};

} // namespace libros
