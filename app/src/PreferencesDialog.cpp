#include "PreferencesDialog.hpp"

#include "Settings.hpp"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QPushButton>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

PreferencesDialog::PreferencesDialog(const QString &language, int fontSize, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Preferencias"));
    language_ = new QComboBox(this);
    language_->addItem(tr("El del ordenador"), QString());
    language_->addItem(QStringLiteral("Español"), QStringLiteral("es"));
    language_->addItem(QStringLiteral("English"), QStringLiteral("en"));
    language_->setCurrentIndex(std::max(0, language_->findData(language)));

    font_ = new QSpinBox(this);
    // Un paso por debajo del mínimo es «el del ordenador».
    font_->setRange(Settings::minimumFontSize - 1, Settings::maximumFontSize);
    font_->setSpecialValueText(tr("El del ordenador"));
    font_->setValue(fontSize > 0 ? fontSize : font_->minimum());

    auto *form = new QFormLayout;
    form->addRow(tr("&Idioma:"), language_);
    form->addRow(tr("&Tamaño de la letra:"), font_);
    auto *buttons = new QDialogButtonBox(this);
    buttons->addButton(tr("Aceptar"), QDialogButtonBox::AcceptRole);
    buttons->addButton(tr("Cancelar"), QDialogButtonBox::RejectRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(buttons);
}

int PreferencesDialog::fontSize() const { return font_->value() > font_->minimum() ? font_->value() : 0; }

} // namespace libros
