#include "IssuesDialog.hpp"

#include "PlainText.hpp"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QVBoxLayout>

namespace libros {

IssuesDialog::IssuesDialog(const QList<Issue> &issues, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Libros con algún problema"));
    resize(820, 460);
    auto *text = new QLabel(tr("Estos ficheros están en tus carpetas, pero no se han podido leer del todo. "
                               "El programa no los cambia ni los borra."),
        this);
    text->setWordWrap(true);

    table_ = new QTableWidget(int(issues.size()), 3, this);
    table_->setHorizontalHeaderLabels({ tr("Fichero"), tr("Qué le pasa"), tr("Carpeta") });
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    table_->horizontalHeader()->resizeSection(2, 200);
    for (int i = 0; i < issues.size(); ++i) {
        const Issue &issue = issues[i];
        // Sin rutas largas (I-5): el nombre y la carpeta en la que está. La ruta, al pasar por encima.
        const QString folder = issue.path.section(QLatin1Char('/'), 0, -2).section(QLatin1Char('/'), -1);
        auto *name = new QTableWidgetItem(issue.path.section(QLatin1Char('/'), -1));
        name->setData(Qt::UserRole, issue.fileId ? *issue.fileId : qint64(0));
        table_->setItem(i, 0, name);
        table_->setItem(i, 1, new QTableWidgetItem(issueText(issue.type)));
        table_->setItem(i, 2, new QTableWidgetItem(folder));
        for (int column = 0; column < 3; ++column)
            table_->item(i, column)->setToolTip(plainToolTip(issue.path));
    }

    auto *buttons = new QDialogButtonBox(this);
    QPushButton *show = buttons->addButton(tr("&Mostrar en carpeta"), QDialogButtonBox::ActionRole);
    buttons->addButton(tr("&Cerrar"), QDialogButtonBox::RejectRole);
    show->setEnabled(false);
    const auto selected = [this]() -> qint64 {
        const int row = table_->currentRow();
        return row >= 0 ? table_->item(row, 0)->data(Qt::UserRole).toLongLong() : 0;
    };
    connect(table_, &QTableWidget::itemSelectionChanged, this, [show, selected] { show->setEnabled(selected() != 0); });
    connect(show, &QPushButton::clicked, this, [this, selected] { emit showRequested(selected()); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text);
    layout->addWidget(table_, 1);
    layout->addWidget(buttons);
}

} // namespace libros
