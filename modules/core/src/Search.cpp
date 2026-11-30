#include "libros/Search.hpp"

#include "libros/Text.hpp"

namespace libros {

QList<qint64> searchIds(Store &store, const SearchQuery &query)
{
    const QString match = matchExpression(query.text);
    // Si el usuario solo ha escrito signos, no hay nada que buscar; devolverlo todo sería
    // desconcertante.
    if (match.isEmpty() && !query.text.trimmed().isEmpty())
        return {};
    return store.searchIds(match, query.order, query.filter);
}

SearchResult search(Store &store, const SearchQuery &query)
{
    const QList<qint64> ids = searchIds(store, query);
    return { store.rows(ids.mid(query.offset, query.limit)), ids.size() };
}

} // namespace libros
