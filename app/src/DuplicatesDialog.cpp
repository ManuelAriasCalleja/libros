#include "DuplicatesDialog.hpp"

#include "LanguageNames.hpp"
#include "PlainText.hpp"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLocale>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

// En los libros, el identificador interno del índice es el número de su grupo; en los grupos, este.
static constexpr quintptr top = ~quintptr(0);

DuplicatesModel::DuplicatesModel(Library &library, const QList<DuplicateGroup> &groups, QObject *parent)
    : QAbstractItemModel(parent)
    , library_(library)
    , groups_(groups)
{
    for (qsizetype i = 0; i < groups_.size(); ++i) {
        if (groups_[i].safe)
            checked_.insert(int(i));
    }
    timer_.setSingleShot(true);
    timer_.setInterval(0);
    connect(&timer_, &QTimer::timeout, this, [this] {
        if (!wanted_.isEmpty())
            library_.loadRows(wanted_);
        wanted_.clear();
    });
    connect(&library_, &Library::rowsReady, this, [this](const QList<SearchRow> &rows) {
        bool any = false;
        for (const SearchRow &row : rows) {
            if (!requested_.contains(row.workId))
                continue;
            rows_.insert(row.workId, row);
            any = true;
        }
        if (any)
            emit loaded();
    });
}

QModelIndex DuplicatesModel::index(int row, int column, const QModelIndex &parent) const
{
    if (!hasIndex(row, column, parent))
        return {};
    return createIndex(row, column, parent.isValid() ? quintptr(parent.row()) : top);
}

QModelIndex DuplicatesModel::parent(const QModelIndex &child) const
{
    return child.isValid() && child.internalId() != top ? createIndex(int(child.internalId()), 0, top) : QModelIndex();
}

int DuplicatesModel::rowCount(const QModelIndex &parent) const
{
    if (!parent.isValid())
        return int(groups_.size());
    return parent.internalId() == top && parent.column() == 0 ? int(groups_[parent.row()].workIds.size()) : 0;
}

int DuplicatesModel::columnCount(const QModelIndex &) const { return 4; }

int DuplicatesModel::groupOf(const QModelIndex &index) const
{
    if (!index.isValid())
        return -1;
    return index.internalId() == top ? index.row() : int(index.internalId());
}

qint64 DuplicatesModel::workAt(const QModelIndex &index) const
{
    const int group = groupOf(index);
    if (group < 0)
        return 0;
    return groups_[group].workIds.value(index.internalId() == top ? 0 : index.row());
}

QVariant DuplicatesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    if (role == Qt::ToolTipRole)
        return plainToolTip(data(index, Qt::DisplayRole).toString());
    if (index.internalId() == top) {
        const DuplicateGroup &group = groups_[index.row()];
        if (role == Qt::CheckStateRole && index.column() == 0)
            return checked_.contains(index.row()) ? Qt::Checked : Qt::Unchecked;
        if (role != Qt::DisplayRole)
            return {};
        if (index.column() == 0)
            return group.title;
        if (index.column() == 1)
            return tr("%Ln libro(s)", nullptr, int(group.workIds.size()));
        if (index.column() == 2) {
            switch (group.reason) {
            case DuplicateReason::Identical:
                return tr("Ficheros idénticos");
            case DuplicateReason::SameTitle:
                return tr("Mismo título y autor");
            case DuplicateReason::SameIsbn:
                return tr("Mismo ISBN, pero con otro título o autor");
            }
        }
        return {};
    }

    if (role != Qt::DisplayRole)
        return {};
    const qint64 id = groups_[int(index.internalId())].workIds[index.row()];
    const auto it = rows_.constFind(id);
    if (it == rows_.constEnd()) {
        if (!requested_.contains(id)) {
            requested_.insert(id);
            wanted_.append(id);
            timer_.start();
        }
        return {};
    }
    switch (index.column()) {
    case 0:
        return it->title;
    case 1:
        return it->authors;
    case 2:
        return formatName(it->formats);
    default:
        return it->location;
    }
}

bool DuplicatesModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid() || index.internalId() != top || role != Qt::CheckStateRole)
        return false;
    if (value.toInt() == Qt::Checked)
        checked_.insert(index.row());
    else
        checked_.remove(index.row());
    emit dataChanged(index, index, { Qt::CheckStateRole });
    emit checksChanged();
    return true;
}

Qt::ItemFlags DuplicatesModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags flags = QAbstractItemModel::flags(index);
    if (index.isValid() && index.internalId() == top && index.column() == 0)
        flags |= Qt::ItemIsUserCheckable;
    return flags;
}

QVariant DuplicatesModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    const QStringList names { tr("Título"), tr("Autor"), tr("Formato"), tr("Dónde está") };
    return names.value(section);
}

QList<QList<qint64>> DuplicatesModel::checkedGroups() const
{
    QList<QList<qint64>> out;
    for (qsizetype i = 0; i < groups_.size(); ++i) {
        if (checked_.contains(int(i)))
            out.append(groups_[i].workIds);
    }
    return out;
}

void DuplicatesModel::setAllChecked(bool on)
{
    checked_.clear();
    for (qsizetype i = 0; on && i < groups_.size(); ++i)
        checked_.insert(int(i));
    if (!groups_.isEmpty())
        emit dataChanged(index(0, 0), index(int(groups_.size()) - 1, 0), { Qt::CheckStateRole });
    emit checksChanged();
}

void DuplicatesModel::removeGroup(int row)
{
    beginResetModel();
    groups_.removeAt(row);
    QSet<int> shifted;
    for (const int i : std::as_const(checked_)) {
        if (i != row)
            shifted.insert(i > row ? i - 1 : i);
    }
    checked_ = shifted;
    endResetModel();
    emit checksChanged();
}

DuplicatesDialog::DuplicatesDialog(Library &library, const QList<DuplicateGroup> &groups, QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Libros repetidos"));
    resize(960, 600);
    model_ = new DuplicatesModel(library, groups, this);
    text_ = new QLabel(this);
    text_->setWordWrap(true);
    view_ = new QTreeView(this);
    view_->setModel(model_);
    view_->setUniformRowHeights(true);
    view_->setAlternatingRowColors(true);
    view_->setAccessibleName(windowTitle());
    view_->header()->setStretchLastSection(true);
    view_->header()->resizeSection(0, 400);
    view_->header()->resizeSection(1, 170);
    view_->header()->resizeSection(2, 160);
    if (groups.size() == 1)
        view_->expandAll();

    auto *all = new QPushButton(tr("Marcar &todos"), this);
    auto *none = new QPushButton(tr("&No marcar ninguno"), this);
    auto *show = new QPushButton(tr("&Ver el libro"), this);
    reject_ = new QPushButton(tr("No son el &mismo libro"), this);
    auto *row = new QHBoxLayout;
    row->addWidget(all);
    row->addWidget(none);
    row->addStretch(1);
    row->addWidget(show);
    row->addWidget(reject_);
    all->setVisible(groups.size() > 1);
    none->setVisible(groups.size() > 1);

    auto *buttons = new QDialogButtonBox(this);
    cleanup_ = buttons->addButton(tr("&Quitar los que sobran…"), QDialogButtonBox::ActionRole);
    group_ = buttons->addButton(QString(), QDialogButtonBox::ActionRole);
    buttons->addButton(tr("&Cerrar"), QDialogButtonBox::RejectRole);
    // Que un Intro despistado no haga nada.
    all->setAutoDefault(false);
    none->setAutoDefault(false);
    group_->setAutoDefault(false);
    cleanup_->setAutoDefault(false);
    show->setAutoDefault(false);
    reject_->setAutoDefault(false);

    connect(all, &QPushButton::clicked, this, [this] { model_->setAllChecked(true); });
    connect(none, &QPushButton::clicked, this, [this] { model_->setAllChecked(false); });
    connect(show, &QPushButton::clicked, this, [this] {
        if (const qint64 id = model_->workAt(view_->currentIndex()))
            emit showRequested(id);
    });
    connect(reject_, &QPushButton::clicked, this, [this] {
        const int current = model_->groupOf(view_->currentIndex());
        if (current < 0)
            return;
        emit rejectRequested({ model_->group(current).workIds });
        model_->removeGroup(current);
        if (model_->rowCount() > 0)
            view_->setCurrentIndex(model_->index(std::min(current, model_->rowCount() - 1), 0));
    });
    connect(group_, &QPushButton::clicked, this, [this] {
        emit groupRequested(model_->checkedGroups());
        accept();
    });
    connect(cleanup_, &QPushButton::clicked, this, [this] {
        const QList<QList<qint64>> checked = model_->checkedGroups();
        accept();
        emit cleanupRequested(checked);
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(model_, &DuplicatesModel::loaded, view_->viewport(), qOverload<>(&QWidget::update));
    connect(model_, &DuplicatesModel::checksChanged, this, &DuplicatesDialog::update);
    const auto onCurrent = [this, show] {
        const bool any = view_->currentIndex().isValid();
        reject_->setEnabled(any);
        show->setEnabled(any);
    };
    connect(view_->selectionModel(), &QItemSelectionModel::currentChanged, this, onCurrent);
    onCurrent();

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text_);
    layout->addWidget(view_, 1);
    layout->addLayout(row);
    layout->addWidget(buttons);
    update();
}

void DuplicatesDialog::update()
{
    const int count = model_->rowCount();
    text_->setText(count == 0
            ? tr("No hay ningún libro que parezca repetido.")
            : tr("Cada grupo parece ser el mismo libro. Si los agrupas, se verán como uno solo, con todos sus "
                 "ficheros. Al agrupar no se borra nada y se puede deshacer. Desmarca los que no sean el mismo."));
    group_->setText(tr("&Agrupar los marcados (%1)").arg(QLocale().toString(model_->checkedCount())));
    group_->setEnabled(model_->checkedCount() > 0);
    cleanup_->setEnabled(model_->checkedCount() > 0);
    view_->setVisible(count > 0);
}

} // namespace libros
