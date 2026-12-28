// Buscar, filtrar y ordenar: la parte del almacén que responde mientras se escribe (NF-1).
//
// Cada criterio es una consulta sencilla que da las obras que lo cumplen, sin ordenar, y que se guarda como
// un conjunto. El orden es una lista con todas las obras, ya hecha. El resultado sale de recorrer esa lista
// una vez, quedándose con las que están en todos los conjuntos.
//
// No se hace en una sola consulta porque entonces decide SQLite por dónde empezar, y sin estadísticas se
// equivoca: con el filtro de colección recorría todos los ficheros por cada libro, y eran minutos.

#include "SearchCache.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"

#include <QSqlQuery>

#include <algorithm>

namespace libros {

SearchCache &Store::searchCache()
{
    // `data_version` cambia con lo que guardan las demás conexiones, y `total_changes`, con lo de esta.
    const std::pair<qint64, qint64> version { scalar(QStringLiteral("PRAGMA data_version")).toLongLong(),
        scalar(QStringLiteral("SELECT total_changes()")).toLongLong() + rollbacks_ };
    if (!searchCache_ || searchCache_->version != version) {
        searchCache_ = std::make_unique<SearchCache>();
        searchCache_->version = version;
    }
    return *searchCache_;
}

const std::vector<qint64> &Store::worksInOrder(SortOrder order)
{
    std::vector<qint64> &works = searchCache().orders[size_t(order)];
    if (!works.empty())
        return works;
    QString orderBy;
    switch (order) { // cada uno tiene su índice, del que sale sin ordenar nada
    case SortOrder::Title:
        orderBy = QStringLiteral("titulo_orden, id");
        break;
    case SortOrder::Author:
        orderBy = QStringLiteral("autor_orden, titulo_orden, id");
        break;
    case SortOrder::Series:
        orderBy = QStringLiteral("serie_orden IS NULL, serie_orden, posicion_serie, titulo_orden, id");
        break;
    case SortOrder::Published:
        orderBy = QStringLiteral("fecha_orden DESC, titulo_orden, id");
        break;
    case SortOrder::Added:
        orderBy = QStringLiteral("incorporada DESC, id DESC");
        break;
    }
    std::vector<qint64> read; // aparte: si falla a medias, no se guarda
    run(QStringLiteral("SELECT id FROM obra WHERE visible = 1 ORDER BY %1").arg(orderBy), {},
        [&](QSqlQuery &q) { read.push_back(q.value(0).toLongLong()); });
    works = std::move(read);
    return works;
}

std::shared_ptr<const WorkSet> Store::rememberedSet(const QString &key, const std::function<void(WorkSet &)> &fill)
{
    constexpr qsizetype most = 64; // unos KB cada uno
    if (const auto known = searchCache().sets.value(key))
        return known;
    const auto set = std::make_shared<WorkSet>();
    fill(*set);
    QHash<QString, std::shared_ptr<const WorkSet>> &sets = searchCache().sets;
    if (sets.size() >= most)
        sets.clear();
    sets.insert(key, set);
    return set;
}

std::shared_ptr<const WorkSet> Store::worksWhere(const QString &sql, const QVariantList &values)
{
    QString key = sql;
    for (const QVariant &value : values)
        key += QLatin1Char('\n') + value.toString();
    return rememberedSet(key, [&](WorkSet &set) {
        run(sql, values, [&](QSqlQuery &q) { set.insert(q.value(0).toLongLong()); });
    });
}

// Las que se han quedado sin ficheros. Suelen ser pocas, y por eso se guardan estas y no las otras.
std::shared_ptr<const WorkSet> Store::hiddenWorks()
{
    return worksWhere(QStringLiteral("SELECT id FROM obra WHERE visible = 0"));
}

std::shared_ptr<const WorkSet> Store::worksWithIdenticalFile()
{
    return rememberedSet(QStringLiteral("identicos"), [this](WorkSet &set) {
        // Ordenados por la huella, los iguales van seguidos.
        std::pair<qint64, qint64> last { 0, -1 };
        qint64 lastWork = 0;
        run(QStringLiteral("SELECT f.huella_completa, f.tamano, e.obra FROM fichero f "
                           "CROSS JOIN edicion e ON e.id = f.edicion "
                           "WHERE f.huella_completa IS NOT NULL AND f.estado <> 'desaparecido' "
                           "ORDER BY f.huella_completa, f.tamano"),
            {}, [&](QSqlQuery &q) {
                const std::pair<qint64, qint64> hash { q.value(0).toLongLong(), q.value(1).toLongLong() };
                const qint64 work = q.value(2).toLongLong();
                if (hash == last) {
                    set.insert(work);
                    set.insert(lastWork);
                }
                last = hash;
                lastWork = work;
            });
    });
}

std::shared_ptr<const WorkSet> Store::probableDuplicates()
{
    return rememberedSet(QStringLiteral("repetidos"), [this](WorkSet &set) {
        const QList<DuplicateGroup> groups = duplicateGroups();
        for (const DuplicateGroup &group : groups) {
            for (const qint64 id : group.workIds)
                set.insert(id);
        }
    });
}

QList<qint64> Store::searchIds(const QString &match, SortOrder order, const SearchFilter &filter)
{
    const Snapshot snapshot(*this);
    QList<std::shared_ptr<const WorkSet>> wanted;
    QList<std::shared_ptr<const WorkSet>> unwanted;

    if (!match.isEmpty()) {
        // Lo que se escribe no se guarda: cambia con cada letra.
        const auto found = std::make_shared<WorkSet>();
        run(QStringLiteral("SELECT rowid FROM indice_metadatos WHERE indice_metadatos MATCH ?"), { match },
            [&](QSqlQuery &q) { found->insert(q.value(0).toLongLong()); });
        wanted << found;
    }

    // Colección, carpeta y formato son del fichero: tiene que cumplirlos todos el mismo.
    if (filter.collectionId || !filter.folder.isEmpty() || !filter.format.isEmpty()) {
        QString sql = QStringLiteral("SELECT e.obra FROM fichero f CROSS JOIN edicion e ON e.id = f.edicion "
                                     "WHERE f.estado <> 'desaparecido'");
        QVariantList values;
        if (filter.collectionId) {
            // Con carpeta, por el índice de las rutas. Sin ella es media tabla, o entera, y cuesta menos
            // recorrerla seguida: el «+» le quita el índice.
            sql += filter.folder.isEmpty() ? QStringLiteral(" AND +f.coleccion = ?") : QStringLiteral(" AND f.coleccion = ?");
            values << *filter.collectionId;
        }
        if (!filter.folder.isEmpty()) {
            // Todas las rutas que empiezan por «carpeta/»: «0» es el carácter que sigue a «/».
            sql += QStringLiteral(" AND f.ruta_clave >= ? AND f.ruta_clave < ?");
            values << pathKey(filter.folder) + QLatin1Char('/') << pathKey(filter.folder) + QLatin1Char('0');
            // En Linux puede haber dos que solo se distingan en las mayúsculas.
            sql += QStringLiteral(" AND f.ruta >= ? AND f.ruta < ?");
            values << filter.folder + QLatin1Char('/') << filter.folder + QLatin1Char('0');
        }
        if (!filter.format.isEmpty()) {
            sql += QStringLiteral(" AND f.formato = ?");
            values << filter.format;
        }
        wanted << worksWhere(sql, values);
    }
    if (!filter.language.isEmpty())
        wanted << worksWhere(QStringLiteral("SELECT obra FROM edicion WHERE idioma = ?"), { filter.language });
    if (filter.authorId)
        wanted << worksWhere(QStringLiteral("SELECT obra FROM obra_autor WHERE autor = ?"), { *filter.authorId });
    if (filter.seriesId)
        wanted << worksWhere(QStringLiteral("SELECT id FROM obra WHERE serie = ?"), { *filter.seriesId });
    if (filter.tagId)
        wanted << worksWhere(QStringLiteral("SELECT obra FROM obra_etiqueta WHERE etiqueta = ?"), { *filter.tagId });
    if (filter.yearFrom || filter.yearTo) {
        const auto year = [](int y) { return QStringLiteral("%1").arg(y, 4, 10, QLatin1Char('0')); };
        // Vale la fecha de cualquiera de sus ediciones, y no solo la última, que es por la que se ordena: si no, un libro
        // agrupado no saldría por el año que enseña. Las que no tienen fecha no son de ningún año.
        QString sql = QStringLiteral("SELECT obra FROM edicion WHERE fecha > ''");
        QVariantList values;
        if (filter.yearFrom) {
            sql = QStringLiteral("SELECT obra FROM edicion WHERE fecha >= ?");
            values << year(filter.yearFrom);
        }
        if (filter.yearTo) {
            sql += QStringLiteral(" AND fecha < ?");
            values << year(filter.yearTo + 1);
        }
        wanted << worksWhere(sql, values);
    }

    switch (filter.maintenance) {
    case Maintenance::None:
        break;
    case Maintenance::Incomplete:
        wanted << worksWhere(QStringLiteral("SELECT id FROM obra WHERE datos_incompletos = 1"));
        break;
    case Maintenance::NoCover:
        // Los cómics enseñan su primera página, y Calibre suele poner una portada al lado.
        unwanted << worksWhere(QStringLiteral("SELECT e.obra FROM fichero f CROSS JOIN edicion e ON e.id = f.edicion "
                                              "WHERE f.estado <> 'desaparecido' "
                                              "AND (f.portada <> '' OR f.firma_externa <> 0 OR f.formato IN ('cbz', 'cbr'))"));
        break;
    case Maintenance::NoAuthor:
        unwanted << worksWhere(QStringLiteral("SELECT obra FROM obra_autor WHERE papel = 'autor'"));
        break;
    case Maintenance::NoLanguage:
        unwanted << worksWhere(QStringLiteral("SELECT obra FROM edicion WHERE idioma <> ''"));
        break;
    case Maintenance::ExactDuplicates:
        wanted << worksWithIdenticalFile();
        break;
    case Maintenance::ProbableDuplicates:
        wanted << probableDuplicates();
        break;
    case Maintenance::Corrected:
        // De las ediciones, la que se enseña: lo corregido en otra no se ve, ni se puede volver atrás.
        wanted << worksWhere(QStringLiteral(
            "SELECT obra FROM correccion WHERE obra IS NOT NULL UNION ALL "
            "SELECT e.obra FROM correccion c CROSS JOIN edicion e ON e.id = c.edicion WHERE e.id = "
            "(SELECT f.edicion FROM edicion x JOIN fichero f ON f.edicion = x.id JOIN obra o ON o.id = x.obra "
            "WHERE x.obra = e.obra ORDER BY (f.id IS o.principal) DESC, f.id LIMIT 1)"));
        break;
    case Maintenance::Grouped:
        wanted << worksWhere(QStringLiteral("SELECT obra FROM edicion GROUP BY obra HAVING count(*) > 1"));
        break;
    }

    QList<qint64> ids;
    for (const qint64 id : worksInOrder(order)) {
        const auto has = [id](const std::shared_ptr<const WorkSet> &set) { return set->contains(id); };
        if (std::all_of(wanted.cbegin(), wanted.cend(), has) && std::none_of(unwanted.cbegin(), unwanted.cend(), has))
            ids.append(id);
    }
    return ids;
}

qint64 Store::countMatches(const QString &match)
{
    if (match.isEmpty())
        return scalar(QStringLiteral("SELECT count(*) FROM obra WHERE visible = 1")).toLongLong();
    return searchIds(match, SortOrder::Title).size();
}

namespace {

// Cuenta obras distintas de cada grupo, dándole las obras en orden.
struct DistinctCount {
    qint64 last = 0;
    qint64 count = 0;
    void add(qint64 work)
    {
        if (work != last)
            ++count;
        last = work;
    }
};

// El lugar que ocupa cada nombre, por orden de llegada. Casi siempre es el mismo que el anterior.
class Names {
public:
    int at(const QString &name)
    {
        if (last_ >= 0 && names_[last_] == name)
            return last_;
        const auto it = places_.constFind(name);
        if (it != places_.constEnd())
            return last_ = *it;
        places_.insert(name, int(names_.size()));
        names_.append(name);
        return last_ = int(names_.size()) - 1;
    }
    const QStringList &all() const { return names_; }

private:
    QHash<QString, int> places_;
    QStringList names_;
    int last_ = -1;
};

// Los grupos con algún libro, del que más tiene al que menos.
QList<Facet> byCount(const QStringList &names, const std::vector<DistinctCount> &counts)
{
    QList<Facet> facets;
    for (qsizetype i = 0; i < names.size(); ++i) {
        if (counts[size_t(i)].count > 0)
            facets.append({ 0, names[i], counts[size_t(i)].count });
    }
    std::sort(facets.begin(), facets.end(),
        [](const Facet &a, const Facet &b) { return a.count != b.count ? a.count > b.count : a.name < b.name; });
    return facets;
}

} // namespace

// Una sola pasada por los ficheros para los tres recuentos. Con count(DISTINCT), SQLite los ordena y los
// guarda aparte en cada uno.
Facets Store::facets()
{
    // Una colección con miles de carpetas (una biblioteca de Calibre tiene una por autor) no
    // se puede elegir en una lista.
    constexpr qsizetype maxFolders = 200;

    // Todo de la misma foto del catálogo: entre una consulta y otra puede añadirse o quitarse
    // una colección.
    const Snapshot snapshot(*this);

    struct Place {
        qint64 work;
        int collection;
        int folder;
        int format;
    };
    std::vector<Place> files;
    Names collectionIds, folders, formats;
    run(QStringLiteral("SELECT e.obra, f.coleccion, substr(f.ruta, 1, instr(f.ruta, '/') - 1), f.formato "
                       "FROM fichero f CROSS JOIN edicion e ON e.id = f.edicion WHERE f.estado <> 'desaparecido'"),
        {}, [&](QSqlQuery &q) {
            const QString collection = q.value(1).toString();
            const QString folder = q.value(2).toString();
            files.push_back({ q.value(0).toLongLong(), collectionIds.at(collection),
                folder.isEmpty() ? -1 : folders.at(collection + QLatin1Char('/') + folder), formats.at(q.value(3).toString()) });
        });
    std::sort(files.begin(), files.end(), [](const Place &a, const Place &b) { return a.work < b.work; });
    std::vector<DistinctCount> inCollection(size_t(collectionIds.all().size()));
    std::vector<DistinctCount> inFolder(size_t(folders.all().size()));
    std::vector<DistinctCount> inFormat(size_t(formats.all().size()));
    for (const Place &file : files) {
        inCollection[size_t(file.collection)].add(file.work);
        if (file.folder >= 0)
            inFolder[size_t(file.folder)].add(file.work);
        inFormat[size_t(file.format)].add(file.work);
    }

    Facets facets;
    const QList<Collection> all = collections();
    for (const Collection &c : all) {
        CollectionFacet facet { c, 0, {} };
        const QString id = QString::number(c.id);
        const qsizetype at = collectionIds.all().indexOf(id);
        if (at >= 0)
            facet.count = inCollection[size_t(at)].count;
        const QString prefix = id + QLatin1Char('/');
        for (qsizetype i = 0; i < folders.all().size(); ++i) {
            if (folders.all()[i].startsWith(prefix))
                facet.folders.append({ 0, folders.all()[i].mid(prefix.size()), inFolder[size_t(i)].count });
        }
        if (facet.folders.size() > maxFolders)
            facet.folders.clear();
        std::sort(facet.folders.begin(), facet.folders.end(), [](const Facet &a, const Facet &b) {
            const int order = a.name.compare(b.name, Qt::CaseInsensitive);
            return order != 0 ? order < 0 : a.name < b.name;
        });
        facets.collections.append(facet);
    }
    facets.formats = byCount(formats.all(), inFormat);

    const std::shared_ptr<const WorkSet> hidden = hiddenWorks();
    Names languages;
    std::vector<std::pair<qint64, int>> editions;
    run(QStringLiteral("SELECT obra, idioma FROM edicion WHERE idioma <> ''"), {}, [&](QSqlQuery &q) {
        const qint64 work = q.value(0).toLongLong();
        if (!hidden->contains(work))
            editions.emplace_back(work, languages.at(q.value(1).toString()));
    });
    std::sort(editions.begin(), editions.end());
    std::vector<DistinctCount> inLanguage(size_t(languages.all().size()));
    for (const auto &[work, language] : editions)
        inLanguage[size_t(language)].add(work);
    facets.languages = byCount(languages.all(), inLanguage);

    // Todos los de cada etiqueta, que se cuentan sin salir del índice, menos los que no se ven.
    QHash<qint64, qint64> tagged;
    run(QStringLiteral("SELECT etiqueta, count(*) FROM obra_etiqueta GROUP BY etiqueta"), {},
        [&](QSqlQuery &q) { tagged.insert(q.value(0).toLongLong(), q.value(1).toLongLong()); });
    run(QStringLiteral("SELECT oe.etiqueta FROM obra o CROSS JOIN obra_etiqueta oe ON oe.obra = o.id WHERE o.visible = 0"),
        {}, [&](QSqlQuery &q) { --tagged[q.value(0).toLongLong()]; });
    run(QStringLiteral("SELECT id, nombre FROM etiqueta ORDER BY clave"), {}, [&](QSqlQuery &q) {
        const qint64 id = q.value(0).toLongLong();
        if (const qint64 count = tagged.value(id); count > 0)
            facets.tags.append({ id, q.value(1).toString(), count });
    });

    facets.books = countMatches({});
    facets.issues = scalar(QStringLiteral("SELECT count(*) FROM incidencia")).toLongLong();
    return facets;
}

} // namespace libros
