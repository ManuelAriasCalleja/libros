#include "CopyDialog.hpp"

#include "LanguageNames.hpp"
#include "PlainText.hpp"

#include <QDialogButtonBox>
#include <QLocale>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

namespace {

QString sizeText(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat); }

} // namespace

CopyDialog::CopyDialog(
    Library &library, const QList<Device> &devices, const QList<qint64> &workIds, QWidget *parent)
    : QDialog(parent)
    , library_(library)
    , devices_(devices)
    , workIds_(workIds)
{
    setWindowTitle(tr("Copiar al eReader"));
    text_ = new QLabel(tr("¿A qué eReader quieres copiar %Ln libro(s)?", nullptr, int(workIds.size())), this);
    text_->setTextFormat(Qt::PlainText); // lleva nombres de discos y de colecciones
    text_->setWordWrap(true);
    devicesBox_ = new QComboBox(this);
    for (const Device &device : devices_)
        devicesBox_->addItem(device.freeBytes >= 0
                ? tr("%1 (quedan %2 libres)").arg(device.name, sizeText(device.freeBytes))
                : device.name);
    devicesBox_->setAccessibleName(tr("eReader"));
    note_ = new QLabel(tr("No se ha reconocido la marca. Comprueba que es tu eReader y no otra memoria."), this);
    note_->setWordWrap(true);
    progress_ = new QProgressBar(this);
    progress_->setTextVisible(false);
    progress_->setAccessibleName(tr("Progreso"));
    progress_->hide();
    skipped_ = new QListWidget(this);
    skipped_->setSelectionMode(QAbstractItemView::NoSelection);
    skipped_->setWordWrap(true);
    skipped_->hide();

    auto *buttons = new QDialogButtonBox(this);
    copy_ = buttons->addButton(tr("&Copiar"), QDialogButtonBox::ActionRole);
    copy_->setDefault(true);
    close_ = buttons->addButton(tr("Cancelar"), QDialogButtonBox::RejectRole);
    close_->setAutoDefault(false);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text_);
    layout->addWidget(devicesBox_);
    layout->addWidget(note_);
    layout->addWidget(progress_);
    layout->addWidget(skipped_, 1);
    layout->addStretch(0);
    layout->addWidget(buttons);
    setMinimumWidth(fontMetrics().averageCharWidth() * 64);

    connect(devicesBox_, &QComboBox::currentIndexChanged, this, &CopyDialog::updateNote);
    connect(copy_, &QPushButton::clicked, this, &CopyDialog::start);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(&library_, &Library::copyProgress, this, &CopyDialog::showProgress);
    connect(&library_, &Library::copyDone, this, &CopyDialog::finish);
    updateNote();
}

void CopyDialog::updateNote()
{
    const int at = devicesBox_->currentIndex();
    note_->setVisible(at >= 0 && devices_[at].kind == DeviceKind::Other);
    fit();
}

// El diálogo no crece solo cuando un texto pasa a ocupar más líneas.
void CopyDialog::fit()
{
    layout()->activate();
    adjustSize();
}

void CopyDialog::start()
{
    const int at = devicesBox_->currentIndex();
    if (stage_ != Stage::Choosing || at < 0)
        return;
    stage_ = Stage::Copying;
    device_ = devices_[at];
    text_->setText(tr("Preparando la copia…"));
    devicesBox_->hide();
    note_->hide();
    copy_->hide();
    progress_->setRange(0, 0);
    progress_->show();
    close_->setText(tr("Parar"));
    text_->setMinimumHeight(fontMetrics().lineSpacing() * 2); // que no baile con cada título
    fit();
    library_.copyToDevice(workIds_, device_);
}

void CopyDialog::showProgress(const CopyProgress &p)
{
    if (stage_ != Stage::Copying || !close_->isEnabled())
        return;
    const QLocale locale;
    const QString title = fontMetrics().elidedText(p.title, Qt::ElideRight, fontMetrics().averageCharWidth() * 50);
    text_->setText(tr("Copiando «%1» en «%2»: %3 de %4")
                       .arg(title, device_.name, locale.toString(std::min(p.done + 1, p.total)),
                           locale.toString(p.total)));
    // En milésimas: los bytes no caben en un int.
    progress_->setRange(0, 1000);
    progress_->setValue(p.totalBytes > 0 ? int(double(p.bytes) / double(p.totalBytes) * 1000) : 0);
}

void CopyDialog::reject()
{
    if (stage_ != Stage::Copying) {
        QDialog::reject();
        return;
    }
    library_.cancelCopy();
    close_->setEnabled(false); // hasta que diga qué se ha copiado
    text_->setText(tr("Parando la copia…"));
}

void CopyDialog::finish(const CopySummary &summary)
{
    if (stage_ != Stage::Copying)
        return;
    stage_ = Stage::Finished;
    QStringList parts;
    if (summary.copied > 0)
        parts << tr("Se han copiado %Ln libro(s) en «%1».", nullptr, summary.copied).arg(device_.name);
    if (summary.already > 0)
        parts << tr("%Ln libro(s) ya estaba(n) en el eReader.", nullptr, summary.already);
    if (const QString stop = stopText(summary); !stop.isEmpty())
        parts << stop;
    if (!summary.skipped.isEmpty())
        parts << tr("No se han podido copiar %Ln libro(s):", nullptr, int(summary.skipped.size()));
    if (summary.copied > 0 && summary.stop != CopySummary::Stop::Disconnected)
        parts.insert(parts.size() - (summary.skipped.isEmpty() ? 0 : 1),
            tr("Antes de desconectarlo, expúlsalo desde el explorador de archivos."));
    if (parts.isEmpty())
        parts << tr("Esos libros ya no están en el catálogo.");
    text_->setText(parts.join(QStringLiteral("\n\n")));

    for (const SkippedBook &book : summary.skipped)
        skipped_->addItem(tr("%1: %2").arg(breakable(book.title), reasonText(book)));
    skipped_->setVisible(!summary.skipped.isEmpty());
    progress_->hide();
    close_->setText(tr("Cerrar"));
    close_->setEnabled(true);
    close_->setDefault(true);
    close_->setFocus();
    text_->setMinimumHeight(0);
    fit();
}

QString CopyDialog::stopText(const CopySummary &summary) const
{
    switch (summary.stop) {
    case CopySummary::Stop::None:
        break;
    case CopySummary::Stop::Cancelled:
        return tr("La copia se ha parado.");
    case CopySummary::Stop::NoSpace:
        return tr("No queda sitio en «%1»: hacen falta %2 y quedan %3. Elige menos libros, o borra del eReader los que "
                  "ya no quieras.")
            .arg(device_.name, sizeText(summary.neededBytes), sizeText(summary.freeBytes));
    case CopySummary::Stop::Disconnected:
        return tr("«%1» se ha desconectado. Conéctalo y repite la copia: lo que ya esté copiado no se copia otra vez.")
            .arg(device_.name);
    case CopySummary::Stop::NotWritable:
        return tr("«%1» no deja guardar libros. Desconéctalo, vuelve a conectarlo e inténtalo otra vez.")
            .arg(device_.name);
    case CopySummary::Stop::InsideCollection:
        return tr("La carpeta de libros de «%1» es parte de la colección «%2», y el programa nunca cambia nada en tus "
                  "colecciones. Para copiar libros en ella, quita antes esa colección del programa; sus libros no se "
                  "borran.")
            .arg(device_.name, breakable(summary.collection));
    case CopySummary::Stop::Failed:
        return tr("No se ha podido completar la copia.");
    }
    return {};
}

QString CopyDialog::reasonText(const SkippedBook &book) const
{
    switch (book.reason) {
    case SkippedBook::Reason::Format:
        return tr("está en %1, y «%2» no lo abre").arg(formatName(book.formats.join(QStringLiteral(", "))), device_.name);
    case SkippedBook::Reason::Unavailable:
        return tr("su carpeta no está disponible ahora");
    case SkippedBook::Reason::ReadError:
        return tr("no se ha podido leer");
    case SkippedBook::Reason::WriteError:
        return tr("no se ha podido guardar en el eReader");
    }
    return {};
}

} // namespace libros
