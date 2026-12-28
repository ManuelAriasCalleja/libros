#include "FilterPanel.hpp"

#include "LanguageNames.hpp"
#include "PlainText.hpp"

#include <QCompleter>
#include <QDate>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QLocale>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

namespace {

enum ItemRole { CollectionRole = Qt::UserRole + 1, FolderRole, SavedRole };

QComboBox *makeBox(QWidget *parent)
{
    auto *box = new QComboBox(parent);
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    box->setMinimumContentsLength(8);
    return box;
}

} // namespace

// Vuelve a llenar una lista sin perder lo que estaba elegido, ni lo que se está escribiendo o eligiendo.
void FilterPanel::refill(QComboBox *box, const QString &all, const QList<std::pair<QString, QVariant>> &values)
{
    // Con muchas etiquetas cuesta, y durante el escaneo se hace cada poco.
    if (filled_.contains(box) && box->itemText(0) == all && filled_.value(box) == values)
        return;
    const bool typing = box->isEditable() && box->lineEdit()->hasFocus() && box->currentText() != box->itemText(box->currentIndex());
    if (typing || (box->view() && box->view()->isVisible()))
        return; // la próxima vez
    filled_.insert(box, values);
    const QVariant current = box->currentData();
    const QString name = box == format_ ? formatName(current.toString())
        : box == language_              ? languageName(current.toString())
                                        : box->itemText(box->currentIndex());
    box->clear();
    box->addItem(all, QVariant());
    for (const auto &[text, value] : values)
        box->addItem(text, value);
    // Si ya no hay ninguno, deja de filtrarse por él. Lo de una búsqueda guardada, no: sería enseñar otra cosa con su nombre.
    choose(box, fromSaved_ || box->findData(current) >= 0 ? current : QVariant(), name);
}

// Elige un valor, aunque ahora no haya ningún libro que lo tenga.
void FilterPanel::choose(QComboBox *box, const QVariant &value, const QString &name)
{
    if (value.isValid() && box->findData(value) < 0)
        box->addItem(name, value);
    box->setCurrentIndex(value.isValid() ? box->findData(value) : 0);
}

QTreeWidgetItem *FilterPanel::addFolder(QTreeWidgetItem *collection, const QString &name)
{
    auto *item = new QTreeWidgetItem(collection);
    item->setText(0, name);
    item->setData(0, CollectionRole, collection->data(0, CollectionRole));
    item->setData(0, FolderRole, name);
    return item;
}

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
    maintenanceLabel_ = new QLabel(this);
    maintenance_ = makeBox(this);
    for (int i = 0; i <= int(Maintenance::Grouped); ++i)
        maintenance_->addItem(QString(), i);
    maintenanceLabel_->setBuddy(maintenance_);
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
    // Aunque falte sitio, que se vean unas cuantas carpetas.
    tree_->setMinimumHeight(tree_->fontMetrics().height() * 6);
    layout->addWidget(tree_, 1);
    layout->addWidget(add_);
    layout->addSpacing(8);
    layout->addWidget(filtersLabel_);
    // El primero: abajo del todo no se ve con la letra grande o la ventana baja.
    layout->addWidget(maintenanceLabel_);
    layout->addWidget(maintenance_);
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
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this] {
        if (updating_)
            return;
        implicit_ = true;
        if (const std::optional<SavedSearch> search = selectedSearch())
            emit savedSearchChosen(*search);
        else
            changed();
    });
    connect(tree_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &at) {
        QTreeWidgetItem *item = tree_->itemAt(at);
        if (!item)
            return;
        for (const SavedSearch &search : std::as_const(saved_)) {
            if (item->data(0, SavedRole).isValid() && item->data(0, SavedRole).toLongLong() == search.id) {
                emit savedSearchMenuRequested(search, tree_->viewport()->mapToGlobal(at));
                return;
            }
        }
        if (item->data(0, CollectionRole).isValid()) {
            tree_->setCurrentItem(item);
            emit collectionMenuRequested(tree_->viewport()->mapToGlobal(at));
        }
    });
    for (QComboBox *box : { format_, language_, tag_, maintenance_ })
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
    formatLabel_->setText(tr("&Formato"));
    languageLabel_->setText(tr("&Idioma"));
    tagLabel_->setText(tr("E&tiqueta"));
    yearLabel_->setText(tr("&Año de publicación"));
    maintenanceLabel_->setText(tr("&Revisar los libros"));
    const QStringList kinds { tr("Todos los libros"), tr("Con datos incompletos"), tr("Sin portada"), tr("Sin autor"),
        tr("Sin idioma"), tr("Ficheros idénticos"), tr("Parecen repetidos"), tr("Corregidos por mí"), tr("Agrupados") };
    for (int i = 0; i < kinds.size(); ++i)
        maintenance_->setItemText(i, kinds[i]);
    yearFrom_->setAccessibleName(tr("Desde el año"));
    yearTo_->setAccessibleName(tr("Hasta el año"));
    yearFrom_->setSpecialValueText(tr("desde"));
    yearTo_->setSpecialValueText(tr("hasta"));
    clear_->setText(tr("&Quitar filtros"));
    setFacets(facets_);
    updateChips();
}

// Al pasar del tema claro al oscuro, los recuentos se quedaban del color de antes.
void FilterPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && !updating_)
        setFacets(Facets(facets_));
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
    const int scroll = tree_->verticalScrollBar()->value();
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
        item->setToolTip(0, plainToolTip(c.collection.root));
        if (before.collectionId == c.collection.id && before.folder.isEmpty())
            current = item;
        for (const Facet &folder : c.folders) {
            QTreeWidgetItem *child = add(item, folder.name, folder.count);
            child->setData(0, CollectionRole, c.collection.id);
            child->setData(0, FolderRole, folder.name);
            if (before.collectionId == c.collection.id && before.folder == folder.name)
                current = child;
        }
        // La de una búsqueda guardada, aunque ya no haya nada en ella.
        if (fromSaved_ && before.collectionId == c.collection.id && !before.folder.isEmpty()
            && (current->parent() != item || current->data(0, FolderRole).toString() != before.folder))
            current = addFolder(item, before.folder);
        // La primera vez se abre, para que se vea que tiene carpetas dentro.
        const qint64 id = c.collection.id;
        item->setExpanded(known.contains(id) ? expanded.contains(id) : c.folders.size() <= 40);
    }
    if (!saved_.isEmpty()) {
        auto *title = new QTreeWidgetItem(tree_);
        title->setText(0, tr("Búsquedas guardadas"));
        title->setFlags(Qt::ItemIsEnabled);
        for (const SavedSearch &search : std::as_const(saved_)) {
            auto *item = new QTreeWidgetItem(title);
            item->setText(0, search.name);
            item->setData(0, SavedRole, search.id);
        }
        title->setExpanded(true);
    }
    tree_->setCurrentItem(current);
    tree_->verticalScrollBar()->setValue(scroll);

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
    f.maintenance = static_cast<Maintenance>(maintenance_->currentData().toInt());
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
    if (implicit_ && facets_.collections.size() == 1)
        return facets_.collections.first().collection;
    return std::nullopt;
}

void FilterPanel::changed()
{
    if (updating_)
        return;
    fromSaved_ = false;
    updateChips();
    emit filterChanged();
}

void FilterPanel::updateChips()
{
    authorChip_->setVisible(author_.has_value());
    seriesChip_->setVisible(series_.has_value());
    if (author_) {
        authorChip_->setText(tr("Autor: %1  ✕").arg(withoutMnemonic(author_->name)));
        authorChip_->setAccessibleName(tr("Quitar el filtro por el autor %1").arg(author_->name));
    }
    if (series_) {
        seriesChip_->setText(tr("Serie: %1  ✕").arg(withoutMnemonic(series_->name)));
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

void FilterPanel::followAuthor(const NamedRef &before, const NamedRef &now)
{
    if (!author_ || author_->id != before.id || (now.id == author_->id && now.name == author_->name))
        return;
    author_ = now;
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
    if (tag_->findData(tag.id) < 0)
        tag_->addItem(tag.name, tag.id); // todavía no ha llegado la lista que la trae
    tag_->setCurrentIndex(tag_->findData(tag.id));
    updating_ = false;
    changed();
}

QStringList FilterPanel::languages() const
{
    QStringList codes;
    for (const Facet &f : facets_.languages)
        codes << f.name;
    return codes;
}

std::optional<SavedSearch> FilterPanel::selectedSearch() const
{
    const QTreeWidgetItem *item = tree_->currentItem();
    const QVariant id = item ? item->data(0, SavedRole) : QVariant();
    for (const SavedSearch &search : saved_) {
        if (id.isValid() && search.id == id.toLongLong())
            return search;
    }
    return std::nullopt;
}

void FilterPanel::setSavedSearches(const QList<SavedSearch> &searches)
{
    saved_ = searches;
    setFacets(facets_);
}

QJsonObject FilterPanel::toJson() const
{
    const SearchFilter f = filter();
    QJsonObject json;
    if (f.collectionId) {
        json.insert(QStringLiteral("coleccion"), *f.collectionId);
        if (const std::optional<Collection> collection = selectedCollection())
            json.insert(QStringLiteral("coleccion_nombre"), collection->name);
    }
    if (!f.folder.isEmpty())
        json.insert(QStringLiteral("carpeta"), f.folder);
    if (!f.format.isEmpty())
        json.insert(QStringLiteral("formato"), f.format);
    if (!f.language.isEmpty())
        json.insert(QStringLiteral("idioma"), f.language);
    if (f.tagId) {
        json.insert(QStringLiteral("etiqueta"), *f.tagId);
        json.insert(QStringLiteral("etiqueta_nombre"), tag_->itemText(tag_->currentIndex()));
    }
    if (f.yearFrom)
        json.insert(QStringLiteral("desde"), f.yearFrom);
    if (f.yearTo)
        json.insert(QStringLiteral("hasta"), f.yearTo);
    if (f.maintenance != Maintenance::None)
        json.insert(QStringLiteral("revisar"), int(f.maintenance));
    if (author_)
        json.insert(QStringLiteral("autor"),
            QJsonObject { { QStringLiteral("id"), author_->id }, { QStringLiteral("nombre"), author_->name } });
    if (series_)
        json.insert(QStringLiteral("serie"),
            QJsonObject { { QStringLiteral("id"), series_->id }, { QStringLiteral("nombre"), series_->name } });
    return json;
}

void FilterPanel::fromJson(const QJsonObject &json)
{
    {
        const QScopedValueRollback guard(updating_, true);
        QTreeWidgetItem *current = tree_->topLevelItem(0);
        const QVariant collection = json.value(QStringLiteral("coleccion")).toVariant();
        const QString folder = json.value(QStringLiteral("carpeta")).toString();
        for (int i = 0; collection.isValid() && i < tree_->topLevelItemCount(); ++i) {
            QTreeWidgetItem *item = tree_->topLevelItem(i);
            if (item->data(0, CollectionRole) != QVariant(collection.toLongLong()))
                continue;
            current = item;
            for (int j = 0; j < item->childCount(); ++j) {
                if (!folder.isEmpty() && item->child(j)->data(0, FolderRole).toString() == folder)
                    current = item->child(j);
            }
            // Como con lo demás: si ya no hay nada, que no salga nada, y no todo.
            if (!folder.isEmpty() && current == item)
                current = addFolder(item, folder);
        }
        tree_->setCurrentItem(current);
        const QString format = json.value(QStringLiteral("formato")).toString();
        const QString language = json.value(QStringLiteral("idioma")).toString();
        choose(format_, format.isEmpty() ? QVariant() : QVariant(format), formatName(format));
        choose(language_, language.isEmpty() ? QVariant() : QVariant(language), languageName(language));
        choose(tag_, json.contains(QStringLiteral("etiqueta"))
                ? QVariant(json.value(QStringLiteral("etiqueta")).toInteger())
                : QVariant(), json.value(QStringLiteral("etiqueta_nombre")).toString());
        maintenance_->setCurrentIndex(
            std::clamp(json.value(QStringLiteral("revisar")).toInt(), 0, maintenance_->count() - 1));
        yearFrom_->setValue(json.value(QStringLiteral("desde")).toInt(yearFrom_->minimum()));
        yearTo_->setValue(json.value(QStringLiteral("hasta")).toInt(yearTo_->minimum()));
        const auto ref = [&](const QString &key) -> std::optional<NamedRef> {
            if (!json.contains(key))
                return std::nullopt;
            const QJsonObject o = json.value(key).toObject();
            return NamedRef { o.value(QStringLiteral("id")).toInteger(), o.value(QStringLiteral("nombre")).toString() };
        };
        author_ = ref(QStringLiteral("autor"));
        series_ = ref(QStringLiteral("serie"));
    }
    updateChips();
    fromSaved_ = true;
    emit filterChanged();
}

void FilterPanel::clear()
{
    {
        const QScopedValueRollback guard(updating_, true);
        author_.reset();
        series_.reset();
        tree_->setCurrentItem(tree_->topLevelItem(0));
        for (QComboBox *box : { format_, language_, tag_, maintenance_ })
            box->setCurrentIndex(0);
        yearFrom_->setValue(yearFrom_->minimum());
        yearTo_->setValue(yearTo_->minimum());
    }
    changed();
}

} // namespace libros
