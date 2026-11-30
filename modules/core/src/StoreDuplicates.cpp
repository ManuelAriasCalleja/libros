// Libros que parecen el mismo: encontrarlos, agruparlos y separarlos (M-6).

#include "libros/Errors.hpp"
#include "libros/Resolve.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSet>
#include <QSqlQuery>

#include <algorithm>
#include <numeric>
#include <utility>
#include <vector>

namespace libros {

namespace {

struct Node {
    qint64 id;
    QString name;
    QString title; // clave: sin artículo, tildes ni mayúsculas
    QString authors;
};

class UnionFind {
public:
    explicit UnionFind(size_t n)
        : parent_(n)
    {
        std::iota(parent_.begin(), parent_.end(), size_t(0));
    }
    size_t find(size_t i)
    {
        while (parent_[i] != i)
            i = parent_[i] = parent_[parent_[i]];
        return i;
    }
    void join(size_t a, size_t b) { parent_[find(a)] = find(b); }

private:
    std::vector<size_t> parent_;
};

std::pair<qint64, qint64> ordered(qint64 a, qint64 b) { return { std::min(a, b), std::max(a, b) }; }

} // namespace

QList<DuplicateGroup> Store::duplicateGroups()
{
    // Todo de la misma foto del catálogo.
    run(QStringLiteral("BEGIN"));
    const auto end = qScopeGuard([this] {
        try {
            run(QStringLiteral("COMMIT"));
        } catch (const Error &) {
        }
    });

    std::vector<Node> nodes;
    QHash<qint64, size_t> at;
    run(QStringLiteral("SELECT id, titulo FROM obra WHERE visible = 1 ORDER BY titulo_orden, id"), {},
        [&](QSqlQuery &q) {
            at.insert(q.value(0).toLongLong(), nodes.size());
            nodes.push_back({ q.value(0).toLongLong(), q.value(1).toString(),
                titleSortKey(moveTrailingArticle(q.value(1).toString()), QString()), {} });
        });
    run(QStringLiteral("SELECT obra, autor FROM obra_autor WHERE papel = 'autor' ORDER BY obra, autor"), {},
        [&](QSqlQuery &q) {
            if (const auto it = at.constFind(q.value(0).toLongLong()); it != at.constEnd())
                nodes[*it].authors += q.value(1).toString() + QLatin1Char(' ');
        });

    UnionFind same(nodes.size());      // por cualquier motivo seguro
    UnionFind identical(nodes.size()); // por tener un fichero idéntico
    QHash<QString, size_t> byTitle;
    for (size_t i = 0; i < nodes.size(); ++i) {
        // Sin autor, el título solo no basta.
        if (nodes[i].title.isEmpty() || nodes[i].authors.isEmpty())
            continue;
        const QString key = nodes[i].title + QLatin1Char('\n') + nodes[i].authors;
        if (const auto it = byTitle.constFind(key); it != byTitle.constEnd())
            same.join(i, *it);
        else
            byTitle.insert(key, i);
    }
    std::pair<qint64, qint64> lastHash { 0, -1 };
    size_t lastNode = 0;
    run(QStringLiteral("SELECT f.huella_completa, f.tamano, e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion "
                       "WHERE f.huella_completa IS NOT NULL AND f.estado <> 'desaparecido' "
                       "ORDER BY f.huella_completa, f.tamano"),
        {}, [&](QSqlQuery &q) {
            const auto it = at.constFind(q.value(2).toLongLong());
            if (it == at.constEnd())
                return;
            const std::pair<qint64, qint64> hash { q.value(0).toLongLong(), q.value(1).toLongLong() };
            if (hash == lastHash) {
                same.join(*it, lastNode);
                identical.join(*it, lastNode);
            }
            lastHash = hash;
            lastNode = *it;
        });

    // Con el mismo ISBN: si además se titulan igual, son el mismo; si no, se propone sin darlo
    // por seguro, porque hay ISBN mal puestos.
    QList<QList<size_t>> doubtful;
    {
        QString lastIsbn;
        QList<size_t> run_;
        const auto flush = [&] {
            for (qsizetype i = 0; i < run_.size(); ++i) {
                for (qsizetype j = i + 1; j < run_.size(); ++j) {
                    if (!nodes[run_[i]].title.isEmpty() && nodes[run_[i]].title == nodes[run_[j]].title)
                        same.join(run_[i], run_[j]);
                }
            }
            if (run_.size() > 1)
                doubtful.append(run_);
            run_.clear();
        };
        run(QStringLiteral("SELECT isbn, obra FROM edicion WHERE isbn <> '' ORDER BY isbn, obra"), {},
            [&](QSqlQuery &q) {
                const auto it = at.constFind(q.value(1).toLongLong());
                if (it == at.constEnd())
                    return;
                if (q.value(0).toString() != lastIsbn)
                    flush();
                lastIsbn = q.value(0).toString();
                if (!run_.contains(*it))
                    run_.append(*it);
            });
        flush();
    }

    QSet<std::pair<qint64, qint64>> rejected;
    run(QStringLiteral("SELECT menor, mayor FROM distinto"), {},
        [&](QSqlQuery &q) { rejected.insert({ q.value(0).toLongLong(), q.value(1).toLongLong() }); });

    QList<DuplicateGroup> groups;
    // Reparte los miembros de modo que no queden juntos dos que el usuario ha dicho que son
    // distintos.
    const auto add = [&](const QList<size_t> &members, DuplicateReason reason, bool safe) {
        QList<QList<size_t>> clusters;
        for (const size_t m : members) {
            const auto fits = [&](const QList<size_t> &cluster) {
                return std::none_of(cluster.cbegin(), cluster.cend(),
                    [&](size_t other) { return rejected.contains(ordered(nodes[m].id, nodes[other].id)); });
            };
            const auto it = std::find_if(clusters.begin(), clusters.end(), fits);
            if (it != clusters.end())
                it->append(m);
            else
                clusters.append(QList<size_t> { m });
        }
        for (const QList<size_t> &cluster : std::as_const(clusters)) {
            if (cluster.size() < 2)
                continue;
            DuplicateGroup group;
            group.reason = reason;
            group.safe = safe;
            group.title = nodes[cluster.first()].name;
            for (const size_t m : cluster)
                group.workIds.append(nodes[m].id);
            groups.append(group);
        }
    };

    QHash<size_t, QList<size_t>> members;
    QList<size_t> order; // en el de los títulos
    for (size_t i = 0; i < nodes.size(); ++i) {
        QList<size_t> &list = members[same.find(i)];
        if (list.size() == 1)
            order.append(same.find(i));
        list.append(i);
    }
    std::sort(order.begin(), order.end(),
        [&](size_t a, size_t b) { return members[a].first() < members[b].first(); });
    for (const size_t root : std::as_const(order)) {
        const QList<size_t> &list = members[root];
        const size_t first = identical.find(list.first());
        const bool allIdentical = std::all_of(
            list.cbegin(), list.cend(), [&](size_t m) { return identical.find(m) == first; });
        add(list, allIdentical ? DuplicateReason::Identical : DuplicateReason::SameTitle, true);
    }
    for (const QList<size_t> &list : std::as_const(doubtful)) {
        // De cada grupo ya seguro, uno basta para representarlo.
        QSet<size_t> roots;
        QList<size_t> rest;
        for (const size_t m : list) {
            if (!roots.contains(same.find(m)))
                rest.append(m);
            roots.insert(same.find(m));
        }
        add(rest, DuplicateReason::SameIsbn, false);
    }
    return groups;
}

QList<qint64> Store::likelyDuplicatesOf(qint64 workId)
{
    QList<qint64> ids;
    run(QStringLiteral(
            "SELECT DISTINCT o.id FROM obra o WHERE o.visible = 1 AND o.id <> ? AND ("
            "  (o.titulo_orden <> '' AND o.titulo_orden = (SELECT titulo_orden FROM obra WHERE id = ?) AND EXISTS ("
            "     SELECT 1 FROM obra_autor a JOIN obra_autor b ON b.autor = a.autor "
            "     WHERE a.obra = o.id AND b.obra = ? AND a.papel = 'autor' AND b.papel = 'autor'))"
            "  OR o.id IN (SELECT e2.obra FROM fichero f JOIN edicion e ON e.id = f.edicion "
            "     JOIN fichero g ON g.huella_completa = f.huella_completa AND g.tamano = f.tamano "
            "     JOIN edicion e2 ON e2.id = g.edicion "
            "     WHERE e.obra = ? AND f.huella_completa IS NOT NULL AND g.estado <> 'desaparecido')"
            "  OR o.id IN (SELECT e2.obra FROM edicion e JOIN edicion e2 ON e2.isbn = e.isbn AND e2.isbn <> '' "
            "     WHERE e.obra = ? AND e.isbn <> ''))"
            " AND NOT EXISTS (SELECT 1 FROM distinto WHERE menor = min(o.id, ?) AND mayor = max(o.id, ?)) LIMIT 50"),
        { workId, workId, workId, workId, workId, workId, workId },
        [&](QSqlQuery &q) { ids.append(q.value(0).toLongLong()); });
    return ids;
}

// Los repetidos no salen de una consulta: se calculan y se dejan en una tabla temporal, para
// filtrar por ella hasta que el catálogo cambie.
void Store::fillProbableDuplicates()
{
    const qint64 version = scalar(QStringLiteral("PRAGMA data_version")).toLongLong() * 1'000'000'000
        + scalar(QStringLiteral("SELECT total_changes()")).toLongLong();
    if (version == probablesVersion_)
        return;
    const QList<DuplicateGroup> groups = duplicateGroups();
    run(QStringLiteral("CREATE TEMP TABLE IF NOT EXISTS probables (obra INTEGER PRIMARY KEY)"));
    run(QStringLiteral("DELETE FROM temp.probables"));
    for (const DuplicateGroup &group : groups) {
        for (const qint64 id : group.workIds)
            run(QStringLiteral("INSERT OR IGNORE INTO temp.probables (obra) VALUES (?)"), { id });
    }
    // Lo que se acaba de escribir también cuenta como cambios de esta conexión.
    probablesVersion_ = scalar(QStringLiteral("PRAGMA data_version")).toLongLong() * 1'000'000'000
        + scalar(QStringLiteral("SELECT total_changes()")).toLongLong();
}

int Store::groupWorks(const QList<QList<qint64>> &groups)
{
    Transaction transaction(*this);
    QJsonArray history;
    QString name;
    for (const QList<qint64> &requested : groups) {
        // Un libro puede haber quedado dentro de otro en un grupo anterior de la misma tanda.
        QList<qint64> works;
        for (qint64 id : requested) {
            for (int hops = 0; hops < 100; ++hops) {
                if (isLive(id))
                    break;
                const QVariant next = scalar(QStringLiteral("SELECT obra FROM edicion WHERE obra_previa = ?"), { id });
                if (!next.isValid())
                    break;
                id = next.toLongLong();
            }
            if (isLive(id) && !works.contains(id))
                works.append(id);
        }
        if (works.size() < 2)
            continue;

        // Los datos que se enseñan son los del libro mejor descrito: primero lo que haya
        // corregido el usuario, luego lo más completo.
        qint64 target = 0;
        int bestScore = -1;
        for (const qint64 id : std::as_const(works)) {
            const int score
                = scalar(
                    QStringLiteral(
                        "SELECT 1000 * ((SELECT count(*) FROM correccion c WHERE c.obra = o.id) > 0) "
                        "+ 200 * (o.datos_incompletos = 0) + 50 * (o.serie IS NOT NULL) + 40 * (o.descripcion <> '') "
                        "+ 100 * EXISTS (SELECT 1 FROM edicion e JOIN fichero f ON f.edicion = e.id WHERE e.obra = o.id "
                        "    AND (f.portada <> '' OR f.firma_externa <> 0)) "
                        "+ 20 * EXISTS (SELECT 1 FROM edicion e WHERE e.obra = o.id AND e.idioma <> '') "
                        "+ 10 * EXISTS (SELECT 1 FROM edicion e WHERE e.obra = o.id AND e.fecha <> '') "
                        "+ 5 * EXISTS (SELECT 1 FROM edicion e WHERE e.obra = o.id AND e.isbn <> '') "
                        "FROM obra o WHERE o.id = ?"),
                    { id })
                      .toInt();
            if (score > bestScore) {
                bestScore = score;
                target = id;
            }
        }

        const qint64 principal = primaryFile(target);
        const QVariant principalBefore = scalar(QStringLiteral("SELECT principal FROM obra WHERE id = ?"), { target });
        QJsonArray moved;
        for (const qint64 id : std::as_const(works)) {
            if (id == target)
                continue;
            QList<std::pair<qint64, QVariant>> editions;
            run(QStringLiteral("SELECT id, obra_previa FROM edicion WHERE obra = ? ORDER BY id"), { id },
                [&](QSqlQuery &q) { editions.append({ q.value(0).toLongLong(), q.value(1) }); });
            for (const auto &[edition, previous] : std::as_const(editions)) {
                moved.append(QJsonArray { edition, id,
                    previous.isNull() ? QJsonValue() : QJsonValue(previous.toLongLong()) });
                run(QStringLiteral("UPDATE edicion SET obra = ?, obra_previa = coalesce(obra_previa, ?) WHERE id = ?"),
                    { target, id, edition });
            }
            run(QStringLiteral("UPDATE obra SET fecha_orden = '' WHERE id = ?"), { id });
            indexWork(id);
        }
        run(QStringLiteral("UPDATE obra SET principal = ? WHERE id = ?"),
            { principal ? QVariant(principal) : QVariant(), target });
        run(QStringLiteral("UPDATE obra SET fecha_orden = coalesce((SELECT max(e.fecha) FROM edicion e "
                           "WHERE e.obra = obra.id), '') WHERE id = ?"),
            { target });
        indexWork(target);
        name = workTitle(target);
        history.append(QJsonObject { { QStringLiteral("o"), target },
            { QStringLiteral("p"),
                principalBefore.isNull() ? QJsonValue() : QJsonValue(principalBefore.toLongLong()) },
            { QStringLiteral("e"), moved } });
    }
    const int count = int(history.size());
    if (count > 0)
        addHistory(ChangeType::Group, count, count == 1 ? name : QString(),
            count == 1 ? history[0][QStringLiteral("o")].toInteger() : 0, { { QStringLiteral("grupos"), history } });
    transaction.commit();
    return count;
}

int Store::splitWork(qint64 workId)
{
    Transaction transaction(*this);
    const qint64 stays = primaryEdition(workId);
    QList<std::pair<qint64, QVariant>> editions;
    run(QStringLiteral("SELECT id, obra_previa FROM edicion WHERE obra = ? AND id <> ? ORDER BY id"),
        { workId, stays }, [&](QSqlQuery &q) { editions.append({ q.value(0).toLongLong(), q.value(1) }); });
    if (editions.isEmpty())
        return 0;

    const QString added = scalar(QStringLiteral("SELECT incorporada FROM obra WHERE id = ?"), { workId }).toString();
    const QVariant principal = scalar(QStringLiteral("SELECT principal FROM obra WHERE id = ?"), { workId });
    static const QStringList workFields { QStringLiteral("titulo"), QStringLiteral("autores"), QStringLiteral("serie"),
        QStringLiteral("descripcion"), QStringLiteral("etiquetas") };
    QJsonArray moved, created, states, pairs;
    QList<qint64> works { workId };
    for (const auto &[edition, previous] : std::as_const(editions)) {
        // Si vino de otra obra, vuelve a ella, con las correcciones que tuviera.
        const bool reusable = !previous.isNull() && previous.toLongLong() != workId
            && !isLive(previous.toLongLong());
        qint64 work = reusable ? previous.toLongLong() : 0;
        if (!work) {
            work = run(QStringLiteral("INSERT INTO obra (titulo, titulo_orden, incorporada) VALUES ('', '', ?)"),
                { added });
            created.append(work);
        } else {
            states.append(snapshot(work, workFields)); // para poder deshacerlo
        }
        moved.append(QJsonArray { edition, workId,
            previous.isNull() ? QJsonValue() : QJsonValue(previous.toLongLong()) });
        run(QStringLiteral("UPDATE edicion SET obra = ?, obra_previa = NULL WHERE id = ?"), { work, edition });
        // Lo que no esté corregido, como lo digan ahora las fuentes.
        if (const std::optional<ResolvedBook> resolved = resolveStored(work)) {
            for (const QString &name : workFields) {
                if (!isFieldCorrected(work, name))
                    writeField(work, name, resolvedField(*resolved, name));
            }
            updateIncomplete(work,
                (resolved->missingTitle && !isFieldCorrected(work, QStringLiteral("titulo")))
                    || (resolved->missingAuthor && !isFieldCorrected(work, QStringLiteral("autores"))));
        }
        run(QStringLiteral("UPDATE obra SET fecha_orden = coalesce((SELECT max(e.fecha) FROM edicion e "
                           "WHERE e.obra = obra.id), '') WHERE id = ?"),
            { work });
        indexWork(work);
        works.append(work);
    }
    run(QStringLiteral("UPDATE obra SET fecha_orden = coalesce((SELECT max(e.fecha) FROM edicion e "
                       "WHERE e.obra = obra.id), '') WHERE id = ?"),
        { workId });
    indexWork(workId);
    // Separarlos es decir que no son el mismo: no se vuelven a proponer.
    for (qsizetype i = 0; i < works.size(); ++i) {
        for (qsizetype j = i + 1; j < works.size(); ++j) {
            const auto [low, high] = ordered(works[i], works[j]);
            if (!scalar(QStringLiteral("SELECT 1 FROM distinto WHERE menor = ? AND mayor = ?"), { low, high }).isValid()) {
                run(QStringLiteral("INSERT INTO distinto (menor, mayor) VALUES (?, ?)"), { low, high });
                pairs.append(QJsonArray { low, high });
            }
        }
    }
    addHistory(ChangeType::Split, int(works.size()), workTitle(workId), workId,
        { { QStringLiteral("o"), workId },
            { QStringLiteral("p"), principal.isNull() ? QJsonValue() : QJsonValue(principal.toLongLong()) },
            { QStringLiteral("e"), moved }, { QStringLiteral("n_obras"), created },
            { QStringLiteral("s"), states }, { QStringLiteral("d"), pairs } });
    transaction.commit();
    return int(works.size());
}

int Store::rejectGroups(const QList<QList<qint64>> &groups)
{
    Transaction transaction(*this);
    QJsonArray pairs;
    int count = 0;
    for (const QList<qint64> &group : groups) {
        const qsizetype before = pairs.size();
        for (qsizetype i = 0; i < group.size(); ++i) {
            for (qsizetype j = i + 1; j < group.size(); ++j) {
                if (group[i] == group[j])
                    continue;
                const auto [low, high] = ordered(group[i], group[j]);
                const bool known
                    = scalar(QStringLiteral("SELECT 1 FROM distinto WHERE menor = ? AND mayor = ?"), { low, high })
                          .isValid();
                if (known || !isLive(low) || !isLive(high))
                    continue;
                run(QStringLiteral("INSERT INTO distinto (menor, mayor) VALUES (?, ?)"), { low, high });
                pairs.append(QJsonArray { low, high });
            }
        }
        count += pairs.size() > before ? 1 : 0;
    }
    if (count > 0)
        addHistory(ChangeType::Reject, count,
            count == 1 && !groups.isEmpty() && !groups.first().isEmpty() ? workTitle(groups.first().first()) : QString(), 0,
            { { QStringLiteral("d"), pairs } });
    transaction.commit();
    return count;
}

} // namespace libros
