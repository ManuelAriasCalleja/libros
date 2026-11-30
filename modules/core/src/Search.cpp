#include "libros/Search.hpp"

#include "libros/Text.hpp"

namespace libros {

SearchResult search(Store &store, const SearchQuery &query)
{
    SearchResult result;
    const QString match = matchExpression(query.text);
    // Si el usuario solo ha escrito signos, no hay nada que buscar; devolverlo todo sería
    // desconcertante.
    if (match.isEmpty() && !query.text.trimmed().isEmpty())
        return result;
    result.rows = store.search(match, query.order, query.limit, query.offset);
    result.total = result.rows.size() < query.limit && query.offset == 0 ? result.rows.size()
                                                                          : store.countMatches(match);
    return result;
}

} // namespace libros
