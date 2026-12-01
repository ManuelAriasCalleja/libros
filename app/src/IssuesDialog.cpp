#include "IssuesDialog.hpp"

#include "PlainText.hpp"

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

IssuesModel::IssuesModel(const QList<Issue> &issues, QObject *parent)
    : QAbstractTableModel(parent)
    , issues_(issues)
{
}

int IssuesModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(issues_.size()); }

int IssuesModel::columnCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : 3; }

QVariant IssuesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    const Issue &issue = issues_[index.row()];
    if (role == Qt::ToolTipRole)
        return plainToolTip(issue.path);
    if (role != Qt::DisplayRole)
        return {};
    // Sin rutas largas (I-5): el nombre y la carpeta en la que está. La ruta, al pasar por encima.
    switch (index.column()) {
    case 0:
        return issue.path.section(QLatin1Char('/'), -1);
    case 1:
        return issueText(issue.type);
    default:
        return issue.path.section(QLatin1Char('/'), 0, -2).section(QLatin1Char('/'), -1);
    }
}

QVariant IssuesModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    const QStringList names { tr("Fichero"), tr("Qué le pasa"), tr("Carpeta") };
    return names.value(section);
}

qint64 IssuesModel::fileAt(int row) const
{
    return row >= 0 && row < issues_.size() ? issues_[row].fileId.value_or(0) : 0;
}

IssuesDialog::IssuesDialog(const QList<Issue> &issues, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Libros con algún problema"));
    resize(820, 460);
    auto *text = new QLabel(tr("Estos ficheros están en tus carpetas, pero no se han podido leer del todo. "
                               "El programa no los cambia ni los borra."),
        this);
    text->setWordWrap(true);

    model_ = new IssuesModel(issues, this);
    table_ = new QTableView(this);
    table_->setModel(model_);
    table_->setWordWrap(false);
    table_->setTabKeyNavigation(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table_->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    QHeaderView *header = table_->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::Stretch);
    // A la medida de lo que se puede decir, sin mirar todas las filas.
    int width = 0;
    for (int type = 0; type <= int(IssueType::NameClash); ++type)
        width = std::max(width, fontMetrics().horizontalAdvance(issueText(static_cast<IssueType>(type))));
    header->resizeSection(1, width + 24);
    header->resizeSection(2, 200);

    auto *buttons = new QDialogButtonBox(this);
    QPushButton *show = buttons->addButton(tr("&Mostrar en carpeta"), QDialogButtonBox::ActionRole);
    buttons->addButton(tr("&Cerrar"), QDialogButtonBox::RejectRole);
    show->setEnabled(false);
    const auto selected = [this] { return model_->fileAt(table_->currentIndex().row()); };
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        [show, selected] { show->setEnabled(selected() != 0); });
    connect(show, &QPushButton::clicked, this, [this, selected] { emit showRequested(selected()); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text);
    layout->addWidget(table_, 1);
    layout->addWidget(buttons);
}

} // namespace libros
