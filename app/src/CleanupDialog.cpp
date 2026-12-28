#include "CleanupDialog.hpp"

#include "LanguageNames.hpp"
#include "PlainText.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLocale>
#include <QMap>
#include <QScreen>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

namespace {

// En los ficheros, el identificador interno del índice es el número de su libro; en los libros, este.
constexpr quintptr top = ~quintptr(0);

} // namespace

CleanupModel::CleanupModel(const QList<RepeatedBook> &books, QObject *parent)
    : QAbstractItemModel(parent)
    , books_(books)
{
}

QModelIndex CleanupModel::index(int row, int column, const QModelIndex &parent) const
{
    if (!hasIndex(row, column, parent))
        return {};
    return createIndex(row, column, parent.isValid() ? quintptr(parent.row()) : top);
}

QModelIndex CleanupModel::parent(const QModelIndex &child) const
{
    return child.isValid() && child.internalId() != top ? createIndex(int(child.internalId()), 0, top) : QModelIndex();
}

int CleanupModel::rowCount(const QModelIndex &parent) const
{
    if (!parent.isValid())
        return int(rows_.size());
    return parent.internalId() == top && parent.column() == 0 ? int(books_[rows_[parent.row()].book].files.size()) : 0;
}

int CleanupModel::columnCount(const QModelIndex &) const { return ColumnCount; }

QString CleanupModel::actionText(const RepeatedBook &book, const RepeatedFile &file, const Discard *discard) const
{
    if (!discard)
        return tr("Se queda");
    const auto keeper = std::find_if(
        book.files.cbegin(), book.files.cend(), [&](const RepeatedFile &other) { return other.id == discard->keeper; });
    QString reason;
    switch (discard->reason) {
    case DiscardReason::Identical:
        reason = tr("es idéntico a otro");
        break;
    case DiscardReason::SameFormat:
        reason = keeper->cover && !file.cover ? tr("hay otro con portada") : tr("hay otro más grande");
        break;
    case DiscardReason::OtherFormat:
        reason = tr("está en %1").arg(formatName(keeper->format));
        break;
    case DiscardReason::Faulty: // esos no salen aquí
        break;
    }
    return (discard->permanent ? tr("Se borra del todo: %1") : tr("A la papelera: %1")).arg(reason);
}

QVariant CleanupModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    if (role == Qt::ToolTipRole)
        return plainToolTip(data(index, Qt::DisplayRole).toString());
    if (index.internalId() == top) {
        const Row &row = rows_[index.row()];
        if (role == Qt::CheckStateRole && index.column() == NameColumn)
            return unchecked_.contains(row.book) ? Qt::Unchecked : Qt::Checked;
        if (role != Qt::DisplayRole)
            return {};
        if (index.column() == NameColumn)
            return books_[row.book].title;
        if (index.column() == ActionColumn)
            return tr("Sobra(n) %Ln de %1", nullptr, int(row.discards.size()))
                .arg(QLocale().toString(books_[row.book].files.size()));
        return {};
    }

    const Row &row = rows_[int(index.internalId())];
    const RepeatedBook &book = books_[row.book];
    const RepeatedFile &file = book.files[index.row()];
    if (role == Qt::TextAlignmentRole && index.column() == SizeColumn)
        return int(Qt::AlignRight | Qt::AlignVCenter);
    if (role != Qt::DisplayRole)
        return {};
    switch (index.column()) {
    case NameColumn:
        return file.path.section(QLatin1Char('/'), -1);
    case ActionColumn: {
        const auto it = std::find_if(
            row.discards.cbegin(), row.discards.cend(), [&](const Discard &d) { return d.file == file.id; });
        return actionText(book, file, it == row.discards.cend() ? nullptr : &*it);
    }
    case FormatColumn:
        return formatName(file.format);
    case SizeColumn:
        return sizeText(file.size);
    case CoverColumn:
        return file.cover ? tr("Sí") : tr("No");
    default:
        return file.path.section(QLatin1Char('/'), 0, -2);
    }
}

bool CleanupModel::setData(const QModelIndex &index, const QVariant &value, int role)
{
    if (!index.isValid() || index.internalId() != top || role != Qt::CheckStateRole)
        return false;
    if (value.toInt() == Qt::Checked)
        unchecked_.remove(rows_[index.row()].book);
    else
        unchecked_.insert(rows_[index.row()].book);
    emit dataChanged(index, index, { Qt::CheckStateRole });
    emit discardsChanged();
    return true;
}

Qt::ItemFlags CleanupModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags flags = QAbstractItemModel::flags(index);
    if (index.isValid() && index.internalId() == top && index.column() == NameColumn)
        flags |= Qt::ItemIsUserCheckable;
    return flags;
}

QVariant CleanupModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    const QStringList names { tr("Libro"), tr("Qué se hará"), tr("Formato"), tr("Tamaño"), tr("Portada"),
        tr("Dónde está") };
    return names.value(section);
}

void CleanupModel::setRules(const CleanupRules &rules)
{
    beginResetModel();
    rows_.clear();
    for (qsizetype i = 0; i < books_.size(); ++i) {
        const QList<Discard> discards = planCleanup(books_[i], rules);
        if (!discards.isEmpty())
            rows_.append({ i, discards });
    }
    endResetModel();
    emit discardsChanged();
}

QList<Discard> CleanupModel::discards() const
{
    QList<Discard> all;
    for (const Row &row : rows_) {
        if (!unchecked_.contains(row.book))
            all += row.discards;
    }
    return all;
}

qint64 CleanupModel::bytes() const
{
    qint64 total = 0;
    for (const Row &row : rows_) {
        if (unchecked_.contains(row.book))
            continue;
        // Puede haber miles de copias de lo mismo.
        QSet<qint64> gone;
        for (const Discard &discard : row.discards)
            gone << discard.file;
        for (const RepeatedFile &file : books_[row.book].files)
            total += gone.contains(file.id) ? file.size : 0;
    }
    return total;
}

CleanupDialog::CleanupDialog(Library &library, const QList<RepeatedBook> &books, QWidget *parent)
    : RemovalDialog(library, parent)
{
    setWindowTitle(tr("Quitar ficheros repetidos"));
    model_ = new CleanupModel(books, this);
    identical_ = new QCheckBox(tr("De los ficheros &idénticos, dejar solo uno"), choices_);
    identical_->setChecked(true);
    sameFormat_ = new QCheckBox(tr("De los que están en el mismo &formato, dejar solo:"), choices_);
    keep_ = new QComboBox(choices_);
    keep_->addItem(tr("el que tenga portada; si hay varios, el más grande"), int(KeepFirst::WithCover));
    keep_->addItem(tr("el más grande; si hay varios, el que tenga portada"), int(KeepFirst::Largest));
    keep_->setAccessibleName(sameFormat_->text().remove(QLatin1Char('&')));
    keep_->setEnabled(false);
    otherFormats_ = new QCheckBox(tr("De los que están en &varios formatos, quitar los que marques aquí:"), choices_);
    formats_ = new QListWidget(choices_);
    formats_->setAccessibleName(otherFormats_->text().remove(QLatin1Char('&')));
    formats_->setFlow(QListView::LeftToRight);
    formats_->setWrapping(true);
    formats_->setResizeMode(QListView::Adjust);
    formats_->setSpacing(4);
    formats_->setEnabled(false);
    external_ = new QCheckBox(
        tr("Quitar también los que están en &Calibre, que no se entera y los seguirá enseñando"), choices_);

    // Solo los formatos entre los que hay que elegir, con cuántos ficheros hay de cada uno.
    QMap<QString, int> counts;
    bool external = false;
    for (const RepeatedBook &book : books) {
        QSet<QString> found;
        for (const RepeatedFile &file : book.files) {
            found << file.format;
            external = external || file.external;
        }
        if (found.size() < 2)
            continue;
        for (const RepeatedFile &file : book.files)
            ++counts[file.format];
    }
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        auto *item = new QListWidgetItem(
            QStringLiteral("%1 (%2)").arg(formatName(it.key()), QLocale().toString(it.value())), formats_);
        item->setData(Qt::UserRole, it.key());
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    formats_->setFixedHeight(fontMetrics().height() * (counts.size() > 8 ? 5 : 3));
    otherFormats_->setVisible(!counts.isEmpty());
    formats_->setVisible(!counts.isEmpty());
    external_->setVisible(external);

    auto *sameRow = new QHBoxLayout;
    sameRow->addWidget(sameFormat_);
    sameRow->addWidget(keep_, 1);
    auto *optionsLayout = new QVBoxLayout(choices_);
    optionsLayout->setContentsMargins(0, 0, 0, 0);
    optionsLayout->addWidget(identical_);
    optionsLayout->addLayout(sameRow);
    optionsLayout->addWidget(otherFormats_);
    optionsLayout->addWidget(formats_);
    optionsLayout->addWidget(external_);

    view_ = new QTreeView(choices_);
    view_->setModel(model_);
    view_->setUniformRowHeights(true);
    view_->setAlternatingRowColors(true);
    view_->setAccessibleName(windowTitle());
    view_->header()->setStretchLastSection(true);
    const int letter = fontMetrics().averageCharWidth();
    const int widths[] { 38, 34, 10, 12, 10 };
    for (int i = 0; i < int(std::size(widths)); ++i)
        view_->header()->resizeSection(i, letter * widths[i]);
    summary_ = new QLabel(choices_);
    summary_->setWordWrap(true);
    optionsLayout->addWidget(view_, 1);
    optionsLayout->addWidget(summary_);
    resize(QSize(letter * 140, fontMetrics().height() * 38).boundedTo(screen()->availableGeometry().size() * 9 / 10));

    if (books.isEmpty()) {
        text_->setText(tr("No hay ningún libro repetido del que se pueda quitar algo."));
        choices_->hide();
        remove_->hide();
        close_->setText(tr("Cerrar"));
        adjustSize();
    } else {
        text_->setText(
            tr("Elige qué sobra de los libros repetidos. De cada libro se queda siempre al menos un fichero, y "
               "no se quita nada hasta que lo confirmes."));
    }

    for (QCheckBox *box : { identical_, sameFormat_, otherFormats_, external_ })
        connect(box, &QCheckBox::toggled, this, &CleanupDialog::applyRules);
    connect(sameFormat_, &QCheckBox::toggled, keep_, &QWidget::setEnabled);
    connect(otherFormats_, &QCheckBox::toggled, formats_, &QWidget::setEnabled);
    connect(keep_, &QComboBox::currentIndexChanged, this, &CleanupDialog::applyRules);
    connect(formats_, &QListWidget::itemChanged, this, &CleanupDialog::applyRules);
    connect(model_, &CleanupModel::discardsChanged, this, &CleanupDialog::updateSummary);
    connect(remove_, &QPushButton::clicked, this, [this] { start(model_->discards()); });
    applyRules();
}

CleanupRules CleanupDialog::rules() const
{
    CleanupRules rules;
    rules.identical = identical_->isChecked();
    if (sameFormat_->isChecked())
        rules.sameFormat = static_cast<KeepFirst>(keep_->currentData().toInt());
    for (int i = 0; otherFormats_->isChecked() && i < formats_->count(); ++i) {
        if (formats_->item(i)->checkState() == Qt::Checked)
            rules.formats << formats_->item(i)->data(Qt::UserRole).toString();
    }
    rules.external = external_->isChecked();
    return rules;
}

void CleanupDialog::applyRules()
{
    model_->setRules(rules());
    // Con pocos se ve de un vistazo qué ficheros son.
    if (model_->rowCount() <= 20)
        view_->expandAll();
}

void CleanupDialog::updateSummary()
{
    const int count = int(model_->discards().size());
    remove_->setEnabled(count > 0);
    summary_->setText(count > 0
            ? tr("Sobra(n) %Ln fichero(s), que ocupa(n) %1.", nullptr, count).arg(sizeText(model_->bytes()))
            : tr("Con lo que has marcado no sobra ningún fichero."));
}

} // namespace libros
