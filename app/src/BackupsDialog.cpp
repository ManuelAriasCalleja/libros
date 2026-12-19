#include "BackupsDialog.hpp"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QVBoxLayout>

namespace libros {

QString backupDate(const Backup &backup)
{
    const QDateTime when = backup.when.toLocalTime();
    const QLocale locale;
    return locale.toString(when.date(), QLocale::LongFormat) + QStringLiteral(", ")
        + locale.toString(when.time(), QLocale::ShortFormat);
}

BackupsDialog::BackupsDialog(const QList<Backup> &backups, QWidget *parent)
    : QDialog(parent)
    , backups_(backups)
{
    setWindowTitle(tr("Copias de seguridad"));
    resize(560, backups.isEmpty() ? 140 : 380);
    auto *text = new QLabel(backups.isEmpty()
            ? tr("Todavía no hay ninguna copia. El programa hace una al día, por su cuenta, cuando el catálogo cambia.")
            : tr("El programa copia el catálogo una vez al día, por su cuenta. Las copias guardan los datos de los libros y "
                 "tus correcciones; los libros no están en ellas."),
        this);
    text->setWordWrap(true);

    table_ = new QTableWidget(int(backups.size()), 2, this);
    table_->setHorizontalHeaderLabels({ tr("Fecha"), tr("Tamaño") });
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    const QLocale locale;
    for (int i = 0; i < backups.size(); ++i) {
        const QString date = backupDate(backups[i]);
        table_->setItem(i, 0, new QTableWidgetItem(backups[i].aside ? tr("%1 — el que había al recuperar una copia").arg(date) : date));
        auto *size = new QTableWidgetItem(locale.formattedDataSize(backups[i].bytes, 1, QLocale::DataSizeTraditionalFormat));
        size->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        table_->setItem(i, 1, size);
    }
    table_->setVisible(!backups.isEmpty());

    auto *buttons = new QDialogButtonBox(this);
    restore_ = buttons->addButton(tr("&Recuperar esta copia…"), QDialogButtonBox::ActionRole);
    buttons->addButton(tr("&Cerrar"), QDialogButtonBox::RejectRole);
    restore_->setEnabled(false);
    restore_->setVisible(!backups.isEmpty());
    connect(table_, &QTableWidget::itemSelectionChanged, this,
        [this] { restore_->setEnabled(table_->currentRow() >= 0); });
    connect(restore_, &QPushButton::clicked, this, [this] {
        const int row = table_->currentRow();
        if (row >= 0 && row < backups_.size())
            emit restoreRequested(backups_[row]);
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text);
    layout->addWidget(table_, 1);
    if (backups.isEmpty())
        layout->addStretch(1);
    layout->addWidget(buttons);
}

} // namespace libros
