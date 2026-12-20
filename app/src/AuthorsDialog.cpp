#include "AuthorsDialog.hpp"

#include "SelectedRows.hpp"

#include "libros/Text.hpp"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLocale>
#include <QScopedValueRollback>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

void AuthorsModel::setAuthors(const QList<AuthorInfo> &authors, const QList<QList<qint64>> &similar)
{
    beginResetModel();
    authors_ = authors;
    keys_.clear();
    QHash<qint64, int> at;
    for (qsizetype i = 0; i < authors_.size(); ++i) {
        keys_ << fold(authors_[i].name);
        at.insert(authors_[i].id, int(i));
    }
    similar_.clear();
    for (const QList<qint64> &group : similar) {
        QList<int> rows;
        for (const qint64 id : group) {
            if (at.contains(id))
                rows << at.value(id);
        }
        similar_ << rows;
    }
    shown_.clear();
    endResetModel();
    setFilter(text_, onlySimilar_);
}

void AuthorsModel::setFilter(const QString &text, bool onlySimilar)
{
    beginResetModel();
    text_ = text;
    onlySimilar_ = onlySimilar;
    const QStringList words = fold(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const auto matches = [&](int i) {
        return std::all_of(words.cbegin(), words.cend(), [&](const QString &w) { return keys_[i].contains(w); });
    };
    shown_.clear();
    if (onlySimilar) {
        for (qsizetype g = 0; g < similar_.size(); ++g) {
            // Si uno del grupo coincide, se ven todos: se trata de compararlos.
            if (!std::any_of(similar_[g].cbegin(), similar_[g].cend(), matches))
                continue;
            for (const int i : std::as_const(similar_[g]))
                shown_.append({ i, int(g) });
        }
    } else {
        for (int i = 0; i < authors_.size(); ++i) {
            if (matches(i))
                shown_.append({ i, -1 });
        }
    }
    endResetModel();
}

int AuthorsModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(shown_.size()); }

int AuthorsModel::columnCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : 2; }

QVariant AuthorsModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    const auto [author, group] = shown_[index.row()];
    if (role == Qt::DisplayRole)
        return index.column() == 0 ? QVariant(authors_[author].name) : QVariant(QLocale().toString(authors_[author].books));
    // Cada grupo de parecidos, de un tono, para ver dónde acaba uno y empieza otro.
    if (role == Qt::BackgroundRole && group >= 0 && group % 2)
        return QGuiApplication::palette().brush(QPalette::AlternateBase);
    if (role == Qt::TextAlignmentRole && index.column() == 1)
        return int(Qt::AlignRight | Qt::AlignVCenter);
    return {};
}

QVariant AuthorsModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    return section == 0 ? tr("Autor") : tr("Libros");
}

AuthorsDialog::AuthorsDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Autores"));
    resize(620, 640);
    askName = [this](const QStringList &names, const QString &best) {
        QDialog dialog(this);
        dialog.setWindowTitle(windowTitle());
        auto *label = new QLabel(names.size() > 1 ? tr("¿Qué nombre se queda? Puedes elegir uno o escribir otro.")
                                                  : tr("Escribe el nombre correcto."),
            &dialog);
        auto *box = new QComboBox(&dialog);
        box->setEditable(true);
        box->addItems(names);
        box->setCurrentText(best);
        box->setMinimumContentsLength(32);
        auto *buttons = new QDialogButtonBox(&dialog);
        buttons->addButton(tr("Aceptar"), QDialogButtonBox::AcceptRole);
        buttons->addButton(tr("Cancelar"), QDialogButtonBox::RejectRole);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        auto *layout = new QVBoxLayout(&dialog);
        layout->addWidget(label);
        layout->addWidget(box);
        layout->addWidget(buttons);
        return dialog.exec() == QDialog::Accepted ? box->currentText().simplified() : QString();
    };

    auto *text = new QLabel(tr("Si un autor sale con varios nombres, elígelos todos (con la tecla Control) y únelos. "
                               "El programa recordará que son la misma persona."),
        this);
    text->setWordWrap(true);
    search_ = new QLineEdit(this);
    search_->setClearButtonEnabled(true);
    search_->setPlaceholderText(tr("Buscar un autor…"));
    search_->setAccessibleName(tr("Buscar un autor"));
    similar_ = new QCheckBox(tr("Solo los que se &parecen a otro"), this);
    model_ = new AuthorsModel(this);
    view_ = new QTableView(this);
    view_->setModel(model_);
    view_->setAccessibleName(windowTitle());
    view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view_->setShowGrid(false);
    view_->setAlternatingRowColors(true);
    view_->setTabKeyNavigation(false);
    view_->verticalHeader()->hide();
    view_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    view_->verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
    view_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    view_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    auto *buttons = new QDialogButtonBox(this);
    merge_ = buttons->addButton(tr("&Unir los elegidos…"), QDialogButtonBox::ActionRole);
    rename_ = buttons->addButton(tr("Cambiar &nombre…"), QDialogButtonBox::ActionRole);
    show_ = buttons->addButton(tr("&Ver sus libros"), QDialogButtonBox::ActionRole);
    buttons->addButton(tr("&Cerrar"), QDialogButtonBox::RejectRole);
    for (QPushButton *button : { merge_, rename_, show_ })
        button->setAutoDefault(false);

    connect(search_, &QLineEdit::textChanged, this,
        [this] { model_->setFilter(search_->text(), similar_->isChecked()); updateButtons(); });
    connect(similar_, &QCheckBox::toggled, this,
        [this] {
            view_->setAlternatingRowColors(!similar_->isChecked());
            model_->setFilter(search_->text(), similar_->isChecked());
            updateButtons();
        });
    // Entre los parecidos, pulsar uno elige a todos los de su grupo, que es lo que se querrá unir.
    connect(view_, &QTableView::clicked, this, [this](const QModelIndex &index) {
        const int group = model_->groupAt(index.row());
        if (group < 0 || QGuiApplication::keyboardModifiers() != Qt::NoModifier)
            return;
        QItemSelection rows;
        for (int row = 0; row < model_->rowCount(); ++row) {
            if (model_->groupAt(row) == group)
                rows.select(model_->index(row, 0), model_->index(row, 1));
        }
        view_->selectionModel()->select(rows, QItemSelectionModel::ClearAndSelect);
    });
    connect(view_->selectionModel(), &QItemSelectionModel::selectionChanged, this, &AuthorsDialog::updateButtons);
    connect(merge_, &QPushButton::clicked, this, &AuthorsDialog::mergeSelected);
    connect(rename_, &QPushButton::clicked, this, &AuthorsDialog::renameSelected);
    connect(show_, &QPushButton::clicked, this, [this] {
        const QList<AuthorInfo> list = selected();
        if (list.size() == 1) {
            emit showRequested(list.first());
            reject();
        }
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text);
    layout->addWidget(search_);
    layout->addWidget(similar_);
    layout->addWidget(view_, 1);
    layout->addWidget(buttons);
    updateButtons();
}

void AuthorsDialog::setAuthors(const QList<AuthorInfo> &authors, const QList<QList<qint64>> &similar)
{
    const QModelIndex top = view_->indexAt(QPoint(0, 0));
    model_->setAuthors(authors, similar);
    similar_->setText(tr("Solo los que se &parecen a otro (%1)").arg(QLocale().toString(similar.size())));
    if (top.isValid() && top.row() < model_->rowCount())
        view_->scrollTo(model_->index(top.row(), 0), QAbstractItemView::PositionAtTop);
    updateButtons();
}

QList<AuthorInfo> AuthorsDialog::selected() const
{
    QList<AuthorInfo> list;
    const QList<int> rows = selectedRowsOf(view_->selectionModel());
    for (const int row : rows)
        list << model_->author(row);
    return list;
}

void AuthorsDialog::updateButtons()
{
    const qsizetype count = selectedRowsOf(view_->selectionModel()).size();
    merge_->setEnabled(count > 1);
    rename_->setEnabled(count == 1);
    show_->setEnabled(count == 1);
}

void AuthorsDialog::mergeSelected()
{
    const QList<AuthorInfo> list = selected();
    if (list.size() < 2)
        return;
    QStringList names;
    for (const AuthorInfo &a : list)
        names << a.name;
    // Se propone el nombre con más libros, que suele ser el bueno.
    const AuthorInfo best = *std::max_element(
        list.cbegin(), list.cend(), [](const AuthorInfo &a, const AuthorInfo &b) { return a.books < b.books; });
    const QString name = askName(names, best.name);
    if (name.isEmpty())
        return;
    const auto chosen
        = std::find_if(list.cbegin(), list.cend(), [&](const AuthorInfo &a) { return a.name == name; });
    const qint64 into = chosen != list.cend() ? chosen->id : best.id;
    QList<qint64> others;
    for (const AuthorInfo &a : list) {
        if (a.id != into)
            others << a.id;
    }
    emit mergeRequested(into, others, chosen != list.cend() ? QString() : name);
}

void AuthorsDialog::renameSelected()
{
    const QList<AuthorInfo> list = selected();
    if (list.size() != 1)
        return;
    const QString name = askName({ list.first().name }, list.first().name);
    if (!name.isEmpty() && name != list.first().name)
        emit renameRequested(list.first().id, name);
}

} // namespace libros
