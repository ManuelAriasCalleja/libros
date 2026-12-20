#include "PreferencesDialog.hpp"

#include "LanguageNames.hpp"
#include "Settings.hpp"
#include "VerticalScrollArea.hpp"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>

namespace libros {

namespace {

// La rueda es para bajar por la lista: sin esto, al pasar por encima de una casilla cambiaría el programa.
class CalmComboBox : public QComboBox {
public:
    using QComboBox::QComboBox;

protected:
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

} // namespace

PreferencesDialog::PreferencesDialog(
    const QString &language, int fontSize, const QList<FormatViewers> &formats, QWidget *parent)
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
    if (!formats.isEmpty())
        layout->addWidget(makeViewers(formats), 1);
    layout->addWidget(buttons);
}

QWidget *PreferencesDialog::makeViewers(const QList<FormatViewers> &formats)
{
    auto *group = new QGroupBox(tr("Programas para abrir los libros"), this);
    auto *content = new QWidget;
    auto *form = new QFormLayout(content);
    form->setContentsMargins(0, 0, 0, 0);
    for (const FormatViewers &f : formats) {
        auto *box = new CalmComboBox(content);
        box->addItem(tr("El más adecuado (%1)").arg(f.viewers.first().name), QString());
        for (const Viewer &viewer : f.viewers)
            box->addItem(viewer.name, viewer.id);
        box->setCurrentIndex(f.chosen.isEmpty() ? 0 : std::max(0, box->findData(f.chosen)));
        viewers_.insert(f.format, box);
        form->addRow(formatName(f.format) + QLatin1Char(':'), box);
    }
    auto *scroll = new VerticalScrollArea(group);
    scroll->setWidget(content);
    // Con pocos formatos, justo lo que ocupan; con muchos, los demás se ven bajando.
    const int rows = std::min<int>(int(formats.size()), 8);
    scroll->setMinimumHeight(content->sizeHint().height() * rows / int(formats.size()));
    auto *layout = new QVBoxLayout(group);
    layout->addWidget(scroll);
    return group;
}

QString PreferencesDialog::viewer(const QString &format) const
{
    const QComboBox *box = viewers_.value(format);
    return box ? box->currentData().toString() : QString();
}

int PreferencesDialog::fontSize() const { return font_->value() > font_->minimum() ? font_->value() : 0; }

} // namespace libros
