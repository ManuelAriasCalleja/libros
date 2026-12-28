#include "IssuesDialog.hpp"

#include "PlainText.hpp"

#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QScreen>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace libros {

IssuesModel::IssuesModel(const QList<Issue> &issues, QObject *parent)
    : QAbstractTableModel(parent)
    , issues_(issues)
    , checked_(issues.size(), false)
{
    recount();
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
    // Lo que no se puede quitar no lleva casilla.
    if (role == Qt::CheckStateRole && index.column() == 0 && isCheckable(index.row()))
        return checked_[index.row()] ? Qt::Checked : Qt::Unchecked;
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

bool IssuesModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid() || index.column() != 0 || role != Qt::CheckStateRole || !isCheckable(index.row()))
        return false;
    const bool checked = value.toInt() == Qt::Checked;
    if (std::exchange(checked_[index.row()], checked) != checked)
        counts_[issues_[index.row()].type].checked += checked ? 1 : -1;
    emit dataChanged(index, index, { Qt::CheckStateRole });
    emit checksChanged();
    return true;
}

Qt::ItemFlags IssuesModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags flags = QAbstractTableModel::flags(index);
    if (index.isValid() && index.column() == 0 && isCheckable(index.row()))
        flags |= Qt::ItemIsUserCheckable;
    return flags;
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

bool IssuesModel::isCheckable(qsizetype row) const
{
    const Issue &issue = issues_[row];
    return issue.removable && issue.fileId && (externalAllowed_ || !issue.external);
}

void IssuesModel::recount()
{
    counts_.clear();
    for (qsizetype i = 0; i < issues_.size(); ++i) {
        const Issue &issue = issues_[i];
        if (!issue.removable || !issue.fileId)
            continue;
        Count &count = counts_[issue.type];
        count.checkable += isCheckable(i) ? 1 : 0;
        count.checked += checked_[i] ? 1 : 0;
    }
}

void IssuesModel::refreshChecks()
{
    recount();
    if (!issues_.isEmpty())
        emit dataChanged(index(0, 0), index(rowCount() - 1, 0), { Qt::CheckStateRole });
    emit checksChanged();
}

Qt::CheckState IssuesModel::stateOf(IssueType type) const
{
    const Count count = counts_.value(type);
    return count.checked == 0 ? Qt::Unchecked : count.checked == count.checkable ? Qt::Checked : Qt::PartiallyChecked;
}

void IssuesModel::setTypeChecked(IssueType type, bool checked)
{
    for (qsizetype i = 0; i < issues_.size(); ++i) {
        if (issues_[i].type == type && isCheckable(i))
            checked_[i] = checked;
    }
    refreshChecks();
}

bool IssuesModel::hasExternal() const
{
    return std::any_of(
        issues_.cbegin(), issues_.cend(), [](const Issue &issue) { return issue.removable && issue.external; });
}

void IssuesModel::setExternalAllowed(bool allowed)
{
    if (externalAllowed_ == allowed)
        return;
    for (qsizetype i = 0; i < issues_.size(); ++i) {
        const Issue &issue = issues_[i];
        if (issue.external && issue.removable && issue.fileId)
            checked_[i] = allowed && stateOf(issue.type) == Qt::Checked;
    }
    externalAllowed_ = allowed;
    refreshChecks();
}

QList<Discard> IssuesModel::discards() const
{
    QList<Discard> all;
    for (qsizetype i = 0; i < issues_.size(); ++i) {
        const Issue &issue = issues_[i];
        if (checked_[i])
            all.append({ *issue.fileId, 0, DiscardReason::Faulty, !issue.recoverable, issue.type, issue.stamp });
    }
    return all;
}

qint64 IssuesModel::bytes() const
{
    qint64 total = 0;
    for (qsizetype i = 0; i < issues_.size(); ++i)
        total += checked_[i] ? issues_[i].size : 0;
    return total;
}

IssuesDialog::IssuesDialog(Library &library, const QList<Issue> &issues, QWidget *parent)
    : RemovalDialog(library, parent)
{
    setWindowTitle(tr("Libros con algún problema"));
    model_ = new IssuesModel(issues, this);
    const QList<IssueType> types = model_->removableTypes();
    const bool some = !types.isEmpty();
    text_->setText(some ? tr("Estos ficheros están en tus carpetas, pero no se han podido leer del todo. Si quieres "
                             "quitar algunos, márcalos en la lista, o marca aquí todos los que tienen el mismo "
                             "problema. No se quita nada hasta que lo confirmes.")
                        : tr("Estos ficheros están en tus carpetas, pero no se han podido leer del todo."));

    auto *layout = new QVBoxLayout(choices_);
    layout->setContentsMargins(0, 0, 0, 0);
    for (const IssueType type : types) {
        auto *box = new QCheckBox(choices_);
        types_.insert(type, box);
        layout->addWidget(box);
        // Lo que se enseña lo dice el modelo: con algunos marcados y otros no, un clic los marca todos.
        connect(box, &QCheckBox::clicked, this,
            [this, type] { model_->setTypeChecked(type, model_->stateOf(type) != Qt::Checked); });
    }
    external_ = new QCheckBox(
        tr("Quitar también los que están en Cali&bre, que no se entera y los seguirá enseñando"), choices_);
    external_->setVisible(model_->hasExternal());
    layout->addWidget(external_);

    // Un problema no siempre es que el libro esté mal.
    QSet<IssueType> found;
    for (const Issue &issue : issues)
        found << issue.type;
    QStringList notes;
    if (types.contains(IssueType::Protected) || types.contains(IssueType::WrongFormat))
        notes << tr("Los protegidos contra copia y los que no corresponden a su tipo pueden estar bien, y abrirse con "
                    "otro programa.");
    if (std::any_of(found.cbegin(), found.cend(), [](IssueType type) { return !isBookFault(type); }))
        notes << tr("Cuando lo que falla es el disco, un permiso, una carpeta o un nombre, el libro puede estar bien: "
                    "esos no se pueden quitar desde aquí.");
    note_ = new QLabel(notes.join(QLatin1Char('\n')), choices_);
    note_->setTextFormat(Qt::PlainText);
    note_->setWordWrap(true);
    note_->setVisible(!notes.isEmpty());
    layout->addWidget(note_);

    table_ = new QTableView(choices_);
    table_->setModel(model_);
    table_->setWordWrap(false);
    table_->setTabKeyNavigation(false);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setAccessibleName(windowTitle());
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table_->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    QHeaderView *header = table_->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::Stretch);
    // A la medida de lo que se dice, sin medir todas las filas.
    int width = fontMetrics().horizontalAdvance(model_->headerData(1, Qt::Horizontal, Qt::DisplayRole).toString());
    for (const IssueType type : std::as_const(found))
        width = std::max(width, fontMetrics().horizontalAdvance(issueText(type)));
    header->resizeSection(1, width + 24);
    header->resizeSection(2, 200);
    layout->addWidget(table_, 1);
    summary_ = new QLabel(choices_);
    summary_->setWordWrap(true);
    summary_->setVisible(some);
    layout->addWidget(summary_);

    QPushButton *show = buttons_->addButton(tr("&Mostrar en carpeta"), QDialogButtonBox::ActionRole);
    show->setAutoDefault(false);
    show->setEnabled(false);
    remove_->setText(tr("&Quitar los marcados"));
    remove_->setVisible(some);
    close_->setText(tr("&Cerrar"));
    const auto selected = [this] { return model_->fileAt(table_->currentIndex().row()); };
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
        [show, selected] { show->setEnabled(selected() != 0); });
    connect(show, &QPushButton::clicked, this, [this, selected] { emit showRequested(selected()); });
    connect(external_, &QCheckBox::toggled, model_, &IssuesModel::setExternalAllowed);
    connect(model_, &IssuesModel::checksChanged, this, &IssuesDialog::updateChecks);
    connect(remove_, &QPushButton::clicked, this, &IssuesDialog::askAndStart);
    updateChecks();

    const QSize wanted(std::max(820, fontMetrics().averageCharWidth() * 110), fontMetrics().height() * 32);
    resize(wanted.boundedTo(screen()->availableGeometry().size() * 9 / 10));
}

void IssuesDialog::updateChecks()
{
    int count = 0;
    for (auto it = types_.cbegin(); it != types_.cend(); ++it) {
        const Qt::CheckState state = model_->stateOf(it.key());
        const int checkable = model_->checkableCount(it.key());
        it.value()->setText(QStringLiteral("%1 (%2)").arg(issueText(it.key()), QLocale().toString(checkable)));
        it.value()->setEnabled(checkable > 0);
        it.value()->setCheckState(state);
        it.value()->setTristate(state == Qt::PartiallyChecked);
        count += model_->checkedCount(it.key());
    }
    remove_->setEnabled(count > 0);
    summary_->setText(count > 0
            ? tr("Has marcado %Ln fichero(s), que ocupa(n) %1.", nullptr, count).arg(sizeText(model_->bytes()))
            : tr("No has marcado ningún fichero."));
}

void IssuesDialog::askAndStart()
{
    // Cuántos de cada problema: es por lo que se han elegido.
    QStringList lines;
    const QList<IssueType> types = model_->removableTypes();
    for (const IssueType type : types) {
        if (const int count = model_->checkedCount(type))
            lines << QStringLiteral("• %1: %2").arg(issueText(type), QLocale().toString(count));
    }
    start(model_->discards(), lines.join(QLatin1Char('\n')));
}

} // namespace libros
