// Búsqueda por metadatos (B-1, B-2, B-4).
#pragma once

#include "libros/Store.hpp"

#include <QList>
#include <QString>

namespace libros {

struct SearchQuery {
    QString text; // vacío: todos los libros
    SortOrder order = SortOrder::Title;
    int limit = 200;
    int offset = 0;
    SearchFilter filter = {};
};

struct SearchResult {
    QList<SearchRow> rows;
    qint64 total = 0;
};

// Solo qué libros y en qué orden (no mira `limit` ni `offset`).
QList<qint64> searchIds(Store &store, const SearchQuery &query);

SearchResult search(Store &store, const SearchQuery &query);

} // namespace libros
