#include "RemovalDialog.hpp"

#include "PlainText.hpp"

#include <QAbstractButton>
#include <QLocale>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

namespace {

    // Más, en la lista de los que no se han podido quitar, no los lee nadie.
    constexpr qsizetype longestList = 200;

} // namespace

QString sizeText(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat); }

RemovalDialog::RemovalDialog(Library &library, QWidget *parent)
    : QDialog(parent)
    , library_(library)
{
    text_ = new QLabel(this);
    text_->setTextFormat(Qt::PlainText); // lleva nombres de ficheros
    text_->setWordWrap(true);
    choices_ = new QWidget(this);
    progress_ = new QProgressBar(this);
    progress_->setTextVisible(false);
    progress_->setAccessibleName(tr("Progreso"));
    progress_->hide();
    kept_ = new QListWidget(this);
    kept_->setSelectionMode(QAbstractItemView::NoSelection);
    kept_->setWordWrap(true);
    kept_->hide();

    buttons_ = new QDialogButtonBox(this);
    remove_ = buttons_->addButton(tr("&Quitar"), QDialogButtonBox::ActionRole);
    close_ = buttons_->addButton(tr("Cancelar"), QDialogButtonBox::RejectRole);
    // Que un Intro despistado no quite nada.
    remove_->setAutoDefault(false);
    close_->setAutoDefault(false);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text_);
    layout->addWidget(choices_, 1);
    layout->addWidget(progress_);
    layout->addWidget(kept_, 1);
    layout->addWidget(buttons_);

    connect(buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(&library_, &Library::cleanupProgress, this, &RemovalDialog::showProgress);
    connect(&library_, &Library::cleanupDone, this, &RemovalDialog::finish);
}

void RemovalDialog::start(const QList<Discard> &discards, const QString &details)
{
    if (stage_ != Stage::Choosing || discards.isEmpty())
        return;
    const int deleted
        = int(std::count_if(discards.cbegin(), discards.cend(), [](const Discard &d) { return d.permanent; }));
    const int trashed = int(discards.size()) - deleted;
    QStringList parts;
    if (trashed > 0)
        parts << tr("Vas a mandar %Ln fichero(s) a la papelera.", nullptr, trashed);
    if (deleted > 0)
        parts << tr(
            "Vas a borrar del todo %Ln fichero(s), porque donde está(n) no hay papelera: no se podrá(n) recuperar.",
            nullptr, deleted);
    if (!details.isEmpty())
        parts << details;
    parts << tr("¿Quieres seguir?");
    if (!confirm || !confirm(parts.join(QStringLiteral("\n\n")), tr("Quitar")))
        return;
    stage_ = Stage::Working;
    text_->setText(tr("Comprobando los ficheros…"));
    choices_->hide();
    // Los que haya añadido cada uno, también.
    const QList<QAbstractButton *> buttons = buttons_->buttons();
    for (QAbstractButton *button : buttons)
        button->setVisible(button == close_);
    progress_->setRange(0, int(discards.size()));
    progress_->setValue(0);
    progress_->show();
    close_->setText(tr("Parar"));
    library_.cleanUp(discards);
}

void RemovalDialog::showProgress(const CleanupProgress &p)
{
    if (stage_ != Stage::Working || !close_->isEnabled())
        return;
    const QLocale locale;
    text_->setText(tr("Quitando «%1»: %2 de %3")
            .arg(fontMetrics().elidedText(p.name, Qt::ElideRight, fontMetrics().averageCharWidth() * 60),
                locale.toString(p.done), locale.toString(p.total)));
    progress_->setValue(p.done);
}

void RemovalDialog::reject()
{
    if (stage_ != Stage::Working) {
        QDialog::reject();
        return;
    }
    library_.cancelCleanup();
    close_->setEnabled(false); // hasta que diga qué se ha quitado
    text_->setText(tr("Parando…"));
}

void RemovalDialog::finish(const CleanupSummary &summary)
{
    if (stage_ != Stage::Working)
        return;
    stage_ = Stage::Finished;
    QStringList parts;
    if (summary.trashed > 0)
        parts << tr("Se ha(n) mandado %Ln fichero(s) a la papelera.", nullptr, summary.trashed);
    if (summary.deleted > 0)
        parts << tr("Se ha(n) borrado del todo %Ln fichero(s).", nullptr, summary.deleted);
    if (parts.isEmpty())
        parts << tr("No se ha quitado nada.");
    switch (summary.stop) {
    case CleanupSummary::Stop::None:
        break;
    case CleanupSummary::Stop::Cancelled:
        parts << tr("Se ha parado antes de acabar.");
        break;
    case CleanupSummary::Stop::Unknown:
        parts << tr(
            "El sistema no ha dicho dónde ha dejado el último y, por si acaso, no se ha seguido. Mira si está en la "
            "papelera.");
        break;
    case CleanupSummary::Stop::Failed:
        parts << (summary.message.isEmpty() ? tr("No se ha podido completar.") : summary.message);
        break;
    }
    if (!summary.kept.isEmpty())
        parts << tr("No se ha(n) quitado %Ln fichero(s):", nullptr, int(summary.kept.size()));
    text_->setText(parts.join(QStringLiteral("\n\n")));

    for (qsizetype i = 0; i < std::min(longestList, summary.kept.size()); ++i)
        kept_->addItem(tr("%1: %2").arg(breakable(summary.kept[i].name), reasonText(summary.kept[i].reason)));
    if (summary.kept.size() > longestList)
        kept_->addItem(QStringLiteral("…"));
    kept_->setVisible(!summary.kept.isEmpty());
    progress_->hide();
    close_->setText(tr("Cerrar"));
    close_->setEnabled(true);
    close_->setDefault(true);
    close_->setFocus();
    // Sin la lista sobra casi todo el diálogo.
    if (summary.kept.isEmpty()) {
        text_->setMinimumWidth(fontMetrics().averageCharWidth() * 60);
        adjustSize();
    }
}

QString RemovalDialog::reasonText(KeptFile::Reason reason) const
{
    switch (reason) {
    case KeptFile::Reason::Changed:
        return tr("no está, o ha cambiado desde que se buscaron los libros");
    case KeptFile::Reason::Recovered:
        return tr("al volver a leerlo ya no le pasa lo mismo");
    case KeptFile::Reason::KeeperChanged:
        return tr("el que se iba a quedar no está, o ha cambiado");
    case KeptFile::Reason::Different:
        return tr("no se ha podido comprobar que sea idéntico");
    case KeptFile::Reason::SameFile:
        return tr("es el mismo fichero, que está en dos sitios a la vez");
    case KeptFile::Reason::Companions:
        return tr("hay otros ficheros que van con él");
    case KeptFile::Reason::NoTrash:
        return tr("donde está ya no hay papelera");
    case KeptFile::Reason::Failed:
        return tr("no se puede quitar: está abierto, o no tienes permiso");
    }
    return {};
}

} // namespace libros
