// El panel lateral (I-2): colecciones y filtros.
#pragma once

#include "libros/Store.hpp"

#include <QComboBox>
#include <QHash>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QToolButton>
#include <QTreeWidget>
#include <QWidget>

namespace libros {

class FilterPanel : public QWidget {
    Q_OBJECT

public:
    explicit FilterPanel(QWidget *parent = nullptr);

    void setFacets(const Facets &facets);
    SearchFilter filter() const;
    bool hasFilter() const { return !filter().isEmpty(); }
    // La colección elegida en la lista, o la de la carpeta elegida.
    std::optional<Collection> selectedCollection() const;
    // Tras quitar una, la que quede no se da por elegida: quien vuelva a pulsar no quiere quitar otra.
    void requireExplicitCollection() { implicit_ = false; }

    // Desde la ficha: ver los demás libros de un autor, de una serie o con una etiqueta.
    void filterByAuthor(const NamedRef &author);
    std::optional<NamedRef> author() const { return author_; }
    // Si se está filtrando por `before`, se filtra por `now`: es el mismo, con otro nombre o unido a otro.
    void followAuthor(const NamedRef &before, const NamedRef &now);
    void filterBySeries(const NamedRef &series);
    void filterByTag(const NamedRef &tag);
    void clear();
    void retranslate();

    QTreeWidget *tree() const { return tree_; }
    QComboBox *formatBox() const { return format_; }
    QComboBox *languageBox() const { return language_; }
    QComboBox *tagBox() const { return tag_; }
    QComboBox *maintenanceBox() const { return maintenance_; }

    // Para guardar y recuperar una búsqueda (B-8): el filtro, con los nombres de lo que enseña.
    QJsonObject toJson() const;
    void fromJson(const QJsonObject &data);
    void setSavedSearches(const QList<SavedSearch> &searches);
    // La búsqueda guardada elegida en la lista.
    std::optional<SavedSearch> selectedSearch() const;
    const QList<SavedSearch> &savedSearches() const { return saved_; }
    QStringList languages() const;

signals:
    void filterChanged();
    void addFolderRequested();
    void collectionMenuRequested(const QPoint &globalPosition);
    void savedSearchChosen(const libros::SavedSearch &search);
    void savedSearchMenuRequested(const libros::SavedSearch &search, const QPoint &globalPosition);

protected:
    void changeEvent(QEvent *event) override;

private:
    void changed();
    void updateChips();
    void refill(QComboBox *box, const QString &all, const QList<std::pair<QString, QVariant>> &values);
    static void choose(QComboBox *box, const QVariant &value, const QString &name);
    static QTreeWidgetItem *addFolder(QTreeWidgetItem *collection, const QString &name);

    QLabel *collectionsLabel_;
    QTreeWidget *tree_;
    QPushButton *add_;
    QLabel *filtersLabel_;
    QToolButton *authorChip_;
    QToolButton *seriesChip_;
    QLabel *formatLabel_;
    QComboBox *format_;
    QLabel *languageLabel_;
    QComboBox *language_;
    QLabel *tagLabel_;
    QComboBox *tag_;
    QLabel *maintenanceLabel_;
    QComboBox *maintenance_;
    QLabel *yearLabel_;
    QSpinBox *yearFrom_;
    QSpinBox *yearTo_;
    QPushButton *clear_;
    Facets facets_;
    QList<SavedSearch> saved_;
    std::optional<NamedRef> author_;
    bool fromSaved_ = false; // es lo de una búsqueda guardada, tal cual
    std::optional<NamedRef> series_;
    QHash<QComboBox *, QList<std::pair<QString, QVariant>>> filled_;
    bool implicit_ = true;
    bool updating_ = false;
};

} // namespace libros
