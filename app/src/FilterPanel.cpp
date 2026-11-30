#include "FilterPanel.hpp"

#include "LanguageNames.hpp"

#include <QCompleter>
#include <QDate>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QLocale>
#include <QScopedValueRollback>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

namespace {

enum ItemRole { CollectionRole = Qt::UserRole + 1, FolderRole, CountRole };

QComboBox *makeBox(QWidget *parent)
{
    auto *box = new QComboBox(parent);
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    box->setMinimumContentsLength(8);
    return box;
}

// Vuelve a llenar una lista sin perder lo que estaba elegido.
void refill(QComboBox *box, const QString &all, const QList<std::pair<QString, QVariant>> &values)
{
    const QVariant current = box->currentData();
    box->clear();
    box->addItem(all, QVariant());
    for (const auto &[text, value] : values)
        box->addItem(text, value);
    const int at = current.isValid() ? box->findData(current) : 0;
    box->setCurrentIndex(std::max(0, at));
}

} // namespace

FilterPanel::FilterPanel(QWidget *parent)
    : QWidget(parent)
{
    collectionsLabel_ = new QLabel(this);
    tree_ = new QTreeWidget(this);
    tree_->setColumnCount(2);
    tree_->setHeaderHidden(true);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tree_->setUniformRowHeights(true);
    collectionsLabel_->setBuddy(tree_);
    add_ = new QPushButton(this);

    filtersLabel_ = new QLabel(this);
    authorChip_ = new QToolButton(this);
    seriesChip_ = new QToolButton(this);
    for (QToolButton *chip : { authorChip_, seriesChip_ }) {
        chip->setToolButtonStyle(Qt::ToolButtonTextOnly);
        chip->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        chip->hide();
    }
    formatLabel_ = new QLabel(this);
    format_ = makeBox(this);
    formatLabel_->setBuddy(format_);
    languageLabel_ = new QLabel(this);
    language_ = makeBox(this);
    languageLabel_->setBuddy(language_);
    tagLabel_ = new QLabel(this);
    tag_ = makeBox(this);
    tag_->setEditable(true);
    tag_->setInsertPolicy(QComboBox::NoInsert);
    tag_->completer()->setCompletionMode(QCompleter::PopupCompletion);
    tag_->completer()->setFilterMode(Qt::MatchContains);
    tagLabel_->setBuddy(tag_);
    yearLabel_ = new QLabel(this);
    yearFrom_ = new QSpinBox(this);
    yearTo_ = new QSpinBox(this);
    // Un paso por debajo del mínimo significa «cualquiera».
    for (QSpinBox *box : { yearFrom_, yearTo_ }) {
        box->setRange(1399, QDate::currentDate().year() + 1);
        box->setValue(box->minimum());
        box->setKeyboardTracking(false);
    }
    yearLabel_->setBuddy(yearFrom_);
    clear_ = new QPushButton(this);

    auto *years = new QHBoxLayout;
    years->addWidget(yearFrom_, 1);
    years->addWidget(new QLabel(QStringLiteral("–"), this));
    years->addWidget(yearTo_, 1);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(collectionsLabel_);
    layout->addWidget(tree_, 1);
    layout->addWidget(add_);
    layout->addSpacing(8);
    layout->addWidget(filtersLabel_);
    layout->addWidget(authorChip_);
    layout->addWidget(seriesChip_);
    layout->addWidget(formatLabel_);
    layout->addWidget(format_);
    layout->addWidget(languageLabel_);
    layout->addWidget(language_);
    layout->addWidget(tagLabel_);
    layout->addWidget(tag_);
    layout->addWidget(yearLabel_);
    layout->addLayout(years);
    layout->addWidget(clear_);

    connect(add_, &QPushButton::clicked, this, &FilterPanel::addFolderRequested);
    connect(tree_, &QTreeWidget::currentItemChanged, this, &FilterPanel::changed);
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        if (QTreeWidgetItem *item = tree_->itemAt(at); item && item->data(0, CollectionRole).isValid()) {
            tree_->setCurrentItem(item);
            emit collectionMenuRequested(tree_->viewport()->mapToGlobal(at));
        }
    });
    for (QComboBox *box : { format_, language_, tag_ })
        connect(box, &QComboBox::currentIndexChanged, this, &FilterPanel::changed);
    // Escribir algo que no está en la lista, o borrarlo, es no filtrar por etiqueta.
    connect(tag_->lineEdit(), &QLineEdit::editingFinished, this, [this] {
        const int at = tag_->findText(tag_->currentText(), Qt::MatchFixedString);
        tag_->setCurrentIndex(std::max(0, at));
        tag_->setEditText(tag_->itemText(tag_->currentIndex()));
    });
    for (QSpinBox *box : { yearFrom_, yearTo_ })
        connect(box, &QSpinBox::valueChanged, this, &FilterPanel::changed);
    connect(clear_, &QPushButton::clicked, this, &FilterPanel::clear);
    connect(authorChip_, &QToolButton::clicked, this, [this] {
        author_.reset();
        changed();
    });
    connect(seriesChip_, &QToolButton::clicked, this, [this] {
        series_.reset();
        changed();
    });
    retranslate();
    updateChips();
}

void FilterPanel::retranslate()
{
    collectionsLabel_->setText(tr("&Colecciones"));
    tree_->setAccessibleName(tr("Colecciones"));
    add_->setText(tr("Añadir carpeta…"));
    filtersLabel_->setText(QStringLiteral("<b>%1</b>").arg(tr("Filtros").toHtmlEscaped()));
    formatLabel_->setText(tr("F&ormato"));
    languageLabel_->setText(tr("&Idioma"));
    tagLabel_->setText(tr("E&tiqueta"));
    yearLabel_->setText(tr("&Año de publicación"));
    yearFrom_->setAccessibleName(tr("Desde el año"));
    yearTo_->setAccessibleName(tr("Hasta el año"));
    yearFrom_->setSpecialValueText(tr("desde"));
    yearTo_->setSpecialValueText(tr("hasta"));
    clear_->setText(tr("&Quitar filtros"));
    setFacets(facets_);
    updateChips();
}

void FilterPanel::setFacets(const Facets &facets)
{
    const QScopedValueRollback guard(updating_, true);
    const QLocale locale;
    const SearchFilter before = filter();
    QSet<qint64> known;
    QSet<qint64> expanded;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
        const QTreeWidgetItem *item = tree_->topLevelItem(i);
        known.insert(item->data(0, CollectionRole).toLongLong());
        if (item->isExpanded())
            expanded.insert(item->data(0, CollectionRole).toLongLong());
    }

    facets_ = facets;
    tree_->clear();
    const auto add = [&](QTreeWidgetItem *parent, const QString &name, qint64 count) {
        auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
        item->setText(0, name);
        item->setText(1, locale.toString(count));
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setForeground(1, palette().color(QPalette::PlaceholderText));
        return item;
    };
    QTreeWidgetItem *current = add(nullptr, tr("Todos los libros"), facets.books);
    for (const CollectionFacet &c : facets.collections) {
        QTreeWidgetItem *item = add(nullptr,
            c.collection.available ? c.collection.name : tr("%1 (no disponible)").arg(c.collection.name), c.count);
        item->setData(0, CollectionRole, c.collection.id);
        item->setToolTip(0, c.collection.root);
        if (before.collectionId == c.collection.id && before.folder.isEmpty())
            current = item;
        for (const Facet &folder : c.folders) {
            QTreeWidgetItem *child = add(item, folder.name, folder.count);
            child->setData(0, CollectionRole, c.collection.id);
            child->setData(0, FolderRole, folder.name);
            if (before.collectionId == c.collection.id && before.folder == folder.name)
                current = child;
        }
        // La primera vez se abre, para que se vea que tiene carpetas dentro.
        const qint64 id = c.collection.id;
        item->setExpanded(known.contains(id) ? expanded.contains(id) : c.folders.size() <= 40);
    }
    tree_->setCurrentItem(current);

    QList<std::pair<QString, QVariant>> formats, languages, tags;
    for (const Facet &f : facets.formats)
        formats.append({ QStringLiteral("%1 (%2)").arg(formatName(f.name), locale.toString(f.count)), f.name });
    for (const Facet &f : facets.languages)
        languages.append({ QStringLiteral("%1 (%2)").arg(languageName(f.name), locale.toString(f.count)), f.name });
    for (const Facet &f : facets.tags)
        tags.append({ f.name, f.id });
    refill(format_, tr("Todos"), formats);
    refill(language_, tr("Todos"), languages);
    refill(tag_, tr("Todas"), tags);
}

SearchFilter FilterPanel::filter() const
{
    SearchFilter f;
    if (const QTreeWidgetItem *item = tree_->currentItem()) {
        if (item->data(0, CollectionRole).isValid())
            f.collectionId = item->data(0, CollectionRole).toLongLong();
        f.folder = item->data(0, FolderRole).toString();
    }
    f.format = format_->currentData().toString();
    f.language = language_->currentData().toString();
    if (tag_->currentData().isValid())
        f.tagId = tag_->currentData().toLongLong();
    if (yearFrom_->value() > yearFrom_->minimum())
        f.yearFrom = yearFrom_->value();
    if (yearTo_->value() > yearTo_->minimum())
        f.yearTo = yearTo_->value();
    if (author_)
        f.authorId = author_->id;
    if (series_)
        f.seriesId = series_->id;
    return f;
}

std::optional<Collection> FilterPanel::selectedCollection() const
{
    const SearchFilter f = filter();
    for (const CollectionFacet &c : facets_.collections) {
        if (f.collectionId == c.collection.id)
            return c.collection;
    }
    // Con una sola colección, no hay duda de cuál es.
    if (facets_.collections.size() == 1)
        return facets_.collections.first().collection;
    return std::nullopt;
}

void FilterPanel::changed()
{
    if (updating_)
        return;
    updateChips();
    emit filterChanged();
}

void FilterPanel::updateChips()
{
    authorChip_->setVisible(author_.has_value());
    seriesChip_->setVisible(series_.has_value());
    if (author_) {
        authorChip_->setText(tr("Autor: %1  ✕").arg(author_->name));
        authorChip_->setAccessibleName(tr("Quitar el filtro por el autor %1").arg(author_->name));
    }
    if (series_) {
        seriesChip_->setText(tr("Serie: %1  ✕").arg(series_->name));
        seriesChip_->setAccessibleName(tr("Quitar el filtro por la serie %1").arg(series_->name));
    }
    clear_->setEnabled(hasFilter());
}

void FilterPanel::filterByAuthor(const NamedRef &author)
{
    clear();
    author_ = author;
    changed();
}

void FilterPanel::filterBySeries(const NamedRef &series)
{
    clear();
    series_ = series;
    changed();
}

void FilterPanel::filterByTag(const NamedRef &tag)
{
    clear();
    const QScopedValueRollback guard(updating_, true);
    const int at = tag_->findData(tag.id);
    tag_->setCurrentIndex(std::max(0, at));
    updating_ = false;
    changed();
}

void FilterPanel::clear()
{
    {
        const QScopedValueRollback guard(updating_, true);
        author_.reset();
        series_.reset();
        tree_->setCurrentItem(tree_->topLevelItem(0));
        for (QComboBox *box : { format_, language_, tag_ })
            box->setCurrentIndex(0);
        yearFrom_->setValue(yearFrom_->minimum());
        yearTo_->setValue(yearTo_->minimum());
    }
    changed();
}

} // namespace libros
