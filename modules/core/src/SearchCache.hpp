// Lo que se guarda de una búsqueda para la siguiente. Vale mientras no cambie el catálogo.
#pragma once

#include "libros/Store.hpp"

#include <QHash>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

namespace libros {

// Un conjunto de obras: un bit por cada número. SQLite los da seguidos, así que ocupa muy poco, y mirar
// si está una no cuesta nada.
class WorkSet {
public:
    void insert(qint64 id)
    {
        if (id < 0)
            return;
        const auto at = size_t(id);
        if (at >= bits_.size())
            bits_.resize(std::max(at + 1, bits_.size() * 2));
        bits_[at] = true;
    }
    bool contains(qint64 id) const { return id >= 0 && size_t(id) < bits_.size() && bits_[size_t(id)]; }

private:
    std::vector<bool> bits_;
};

struct SearchCache {
    // De qué versión del catálogo es: lo que han cambiado los demás, y lo que ha cambiado esta conexión.
    std::pair<qint64, qint64> version;
    std::array<std::vector<qint64>, 5> orders; // todas las obras, en cada orden; vacío si no se ha pedido
    QHash<QString, std::shared_ptr<const WorkSet>> sets; // las que cumplen cada criterio
};

} // namespace libros
