// Libros que parecen el mismo: encontrarlos, agruparlos y separarlos (M-6).

#include "SearchCache.hpp"
#include "libros/Errors.hpp"
#include "libros/Resolve.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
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

// Los números de 64 bits, como texto: en JSON perderían cifras.
QJsonValue fromHash(const std::optional<quint64> &hash)
{
    return hash ? QJsonValue(QString::number(*hash)) : QJsonValue();
}

std::optional<quint64> toHash(const QJsonValue &value)
{
    bool ok = false;
    const quint64 hash = value.toString().toULongLong(&ok);
    return ok ? std::optional(hash) : std::nullopt;
}

QJsonValue fromStamp(const FileStamp &stamp)
{
    return stamp.size < 0 ? QJsonValue() : QJsonArray { stamp.size, stamp.mtimeMs, fromHash(stamp.quickHash) };
}

FileStamp toStamp(const QJsonValue &value)
{
    // De una versión que no lo apuntaba: no se sabe cómo era.
    return value.isArray() ? FileStamp { value[0].toInteger(-1), value[1].toInteger(), toHash(value[2]) } : FileStamp();
}

QJsonArray fromDiscard(const Discard &discard)
{
    return { discard.file, discard.keeper, int(discard.reason), discard.permanent,
        discard.issue ? QJsonValue(issueCode(*discard.issue)) : QJsonValue(), fromStamp(discard.seen),
        fromStamp(discard.keeperSeen) };
}

Discard toDiscard(const QJsonValue &value)
{
    return { value[0].toInteger(), value[1].toInteger(),
        static_cast<DiscardReason>(std::clamp(value[2].toInt(), 0, int(DiscardReason::Faulty))), value[3].toBool(),
        issueFromCode(value[4].toString()), toStamp(value[5]), toStamp(value[6]) };
}

QJsonArray fromGroups(const QList<QList<qint64>> &groups)
{
    QJsonArray array;
    for (const QList<qint64> &group : groups) {
        QJsonArray ids;
        for (const qint64 id : group)
            ids.append(id);
        array.append(ids);
    }
    return array;
}

std::pair<qint64, qint64> ordered(qint64 a, qint64 b) { return { std::min(a, b), std::max(a, b) }; }

} // namespace

QList<DuplicateGroup> Store::duplicateGroups()
{
    // Todo de la misma foto del catálogo.
    const Snapshot snapshot(*this);

    std::vector<Node> nodes;
    QHash<qint64, size_t> at;
    const std::vector<qint64> &byTitleOrder = worksInOrder(SortOrder::Title);
    nodes.reserve(byTitleOrder.size());
    at.reserve(qsizetype(byTitleOrder.size()));
    for (const qint64 id : byTitleOrder) {
        at.insert(id, nodes.size());
        nodes.push_back({ id, {}, {}, {} });
    }
    // Los títulos, en el orden en que están en el disco: en el suyo hay que ir saltando por toda la tabla.
    run(QStringLiteral("SELECT id, titulo FROM obra WHERE +visible = 1"), {}, [&](QSqlQuery &q) {
        if (const auto it = at.constFind(q.value(0).toLongLong()); it != at.constEnd()) {
            nodes[*it].name = q.value(1).toString();
            nodes[*it].title = titleSortKey(nodes[*it].name, QString());
        }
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
    run(QStringLiteral("SELECT f.huella_completa, f.tamano, e.obra FROM fichero f CROSS JOIN edicion e ON e.id = f.edicion "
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
            // Por el título y no por parejas: un ISBN de relleno lo pueden llevar miles.
            QHash<QString, size_t> titles;
            for (const size_t i : std::as_const(run_)) {
                if (nodes[i].title.isEmpty() || run_.size() < 2)
                    continue;
                if (const auto it = titles.constFind(nodes[i].title); it != titles.constEnd())
                    same.join(i, *it);
                else
                    titles.insert(nodes[i].title, i);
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
                // Las de una misma obra van seguidas.
                if (run_.isEmpty() || run_.last() != *it)
                    run_.append(*it);
            });
        flush();
    }

    // «No son el mismo libro» se dijo de unas obras; si luego se han agrupado con otras, vale para
    // aquella en la que están ahora sus ediciones.
    QHash<qint64, qint64> livesIn;
    run(QStringLiteral("SELECT obra_previa, obra FROM edicion WHERE obra_previa IS NOT NULL"), {},
        [&](QSqlQuery &q) { livesIn.insert(q.value(0).toLongLong(), q.value(1).toLongLong()); });
    const auto live = [&](qint64 id) { return at.contains(id) ? id : livesIn.value(id, id); };
    QSet<std::pair<qint64, qint64>> rejected;
    QSet<qint64> inPairs;
    run(QStringLiteral("SELECT menor, mayor FROM distinto"), {}, [&](QSqlQuery &q) {
        const qint64 a = live(q.value(0).toLongLong());
        const qint64 b = live(q.value(1).toLongLong());
        rejected.insert(ordered(a, b));
        inPairs << a << b;
    });
    QHash<qint64, QList<qint64>> inGroups;
    run(QStringLiteral("SELECT obra, grupo FROM distinto_grupo"), {},
        [&](QSqlQuery &q) { inGroups[live(q.value(0).toLongLong())].append(q.value(1).toLongLong()); });

    QList<DuplicateGroup> groups;
    // Reparte los miembros de modo que no queden juntos dos que el usuario ha dicho que son
    // distintos.
    const auto add = [&](const QList<size_t> &members, DuplicateReason reason, bool safe) {
        struct Cluster {
            QList<size_t> members;
            QSet<qint64> groups;
        };
        std::vector<Cluster> clusters;
        for (const size_t m : members) {
            const qint64 id = nodes[m].id;
            const QList<qint64> groupsOfIt = inGroups.value(id);
            const bool paired = inPairs.contains(id);
            const auto fits = [&](const Cluster &cluster) {
                return std::none_of(groupsOfIt.cbegin(), groupsOfIt.cend(), [&](qint64 g) { return cluster.groups.contains(g); })
                    && !(paired
                        && std::any_of(cluster.members.cbegin(), cluster.members.cend(),
                            [&](size_t other) { return rejected.contains(ordered(id, nodes[other].id)); }));
            };
            auto it = std::find_if(clusters.begin(), clusters.end(), fits);
            if (it == clusters.end())
                it = clusters.insert(clusters.end(), Cluster {});
            it->members.append(m);
            for (const qint64 g : groupsOfIt)
                it->groups << g;
        }
        for (const Cluster &cluster : clusters) {
            if (cluster.members.size() < 2)
                continue;
            DuplicateGroup group;
            group.reason = reason;
            group.safe = safe;
            group.title = nodes[cluster.members.first()].name;
            for (const size_t m : cluster.members)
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
    // Tres consultas que van cada una por su índice: en una sola, con «o», recorría el catálogo entero. Y los
    // CROSS JOIN, para que empiece por ellas y no por todos los libros.
    QList<qint64> ids;
    run(QStringLiteral(
            "SELECT o.id FROM ("
            "  SELECT t.id AS obra FROM obra t WHERE t.visible = 1 AND t.titulo_orden <> '' "
            "     AND t.titulo_orden = (SELECT titulo_orden FROM obra WHERE id = ?) AND EXISTS ("
            "     SELECT 1 FROM obra_autor a CROSS JOIN obra_autor b ON b.autor = a.autor "
            "     WHERE a.obra = t.id AND b.obra = ? AND a.papel = 'autor' AND b.papel = 'autor')"
            "  UNION SELECT e2.obra FROM edicion e CROSS JOIN fichero f ON f.edicion = e.id "
            "     CROSS JOIN fichero g ON g.huella_completa = f.huella_completa AND g.tamano = f.tamano "
            "     CROSS JOIN edicion e2 ON e2.id = g.edicion "
            "     WHERE e.obra = ? AND f.huella_completa IS NOT NULL AND g.estado <> 'desaparecido'"
            "  UNION SELECT e2.obra FROM edicion e CROSS JOIN edicion e2 ON e2.isbn = e.isbn AND e2.isbn <> '' "
            "     WHERE e.obra = ? AND e.isbn <> ''"
            ") p CROSS JOIN obra o ON o.id = p.obra WHERE o.visible = 1 AND o.id <> ? ORDER BY o.id LIMIT 50"),
        { workId, workId, workId, workId, workId },
        [&](QSqlQuery &q) { ids.append(q.value(0).toLongLong()); });
    ids.removeIf([&](qint64 other) { return areDistinct(workId, other); });
    return ids;
}

QList<qint64> Store::identitiesOf(qint64 workId)
{
    QList<qint64> ids { workId };
    run(QStringLiteral("SELECT DISTINCT obra_previa FROM edicion WHERE obra = ? AND obra_previa IS NOT NULL"), { workId },
        [&](QSqlQuery &q) { ids << q.value(0).toLongLong(); });
    return ids;
}

bool Store::areDistinct(qint64 a, qint64 b)
{
    const QList<qint64> as = identitiesOf(a);
    const QList<qint64> bs = identitiesOf(b);
    for (const qint64 x : as) {
        for (const qint64 y : bs) {
            const auto [low, high] = ordered(x, y);
            if (scalar(QStringLiteral("SELECT 1 FROM distinto WHERE menor = ? AND mayor = ? UNION ALL "
                                      "SELECT 1 FROM distinto_grupo p JOIN distinto_grupo q ON q.grupo = p.grupo "
                                      "WHERE p.obra = ? AND q.obra = ? LIMIT 1"),
                    { low, high, low, high })
                    .isValid())
                return true;
        }
    }
    return false;
}

// Apunta que no son el mismo. De unos pocos, pareja a pareja, en `pairs`; de muchos, como un grupo, que
// con mil libros las parejas serían medio millón: devuelve su número, o cero.
qint64 Store::markDistinct(const QList<qint64> &works, QJsonArray &pairs)
{
    constexpr qsizetype few = 8;
    if (works.size() <= few) {
        for (qsizetype i = 0; i < works.size(); ++i) {
            for (qsizetype j = i + 1; j < works.size(); ++j) {
                const auto [low, high] = ordered(works[i], works[j]);
                if (low == high
                    || scalar(QStringLiteral("SELECT 1 FROM distinto WHERE menor = ? AND mayor = ?"), { low, high }).isValid())
                    continue;
                run(QStringLiteral("INSERT INTO distinto (menor, mayor) VALUES (?, ?)"), { low, high });
                pairs.append(QJsonArray { low, high });
            }
        }
        return 0;
    }
    // Si ya hay un grupo con todos ellos, no hay nada que apuntar.
    QHash<qint64, qsizetype> shared;
    for (const qint64 work : works)
        run(QStringLiteral("SELECT grupo FROM distinto_grupo WHERE obra = ?"), { work },
            [&](QSqlQuery &q) { ++shared[q.value(0).toLongLong()]; });
    for (auto it = shared.cbegin(); it != shared.cend(); ++it) {
        if (*it == works.size())
            return 0;
    }
    const qint64 group = scalar(QStringLiteral("SELECT coalesce(max(grupo), 0) + 1 FROM distinto_grupo")).toLongLong();
    for (const qint64 work : works)
        run(QStringLiteral("INSERT OR IGNORE INTO distinto_grupo (grupo, obra) VALUES (?, ?)"), { group, work });
    return group;
}

QJsonArray Store::joinWorks(const QList<QList<qint64>> &groups, QString &name, bool keepFirst)
{
    QJsonArray history;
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
            // Más que todo lo demás junto, pero menos que lo corregido.
            const int first = keepFirst && id == works.first() ? 500 : 0;
            const int score = first
                + scalar(
                    QStringLiteral(
                        "SELECT 1000 * (EXISTS (SELECT 1 FROM correccion c WHERE c.obra = o.id) OR EXISTS "
                        "    (SELECT 1 FROM edicion e JOIN correccion c ON c.edicion = e.id WHERE e.obra = o.id)) "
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

        const QJsonArray sources = signatures(works);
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
        updateSorts(target);
        indexWork(target);
        name = workTitle(target);
        history.append(QJsonObject { { QStringLiteral("o"), target },
            { QStringLiteral("p"),
                principalBefore.isNull() ? QJsonValue() : QJsonValue(principalBefore.toLongLong()) },
            { QStringLiteral("e"), moved }, { QStringLiteral("f"), sources } });
    }
    return history;
}

int Store::groupWorks(const QList<QList<qint64>> &groups, bool keepFirst)
{
    Transaction transaction(*this);
    QString name;
    const QJsonArray history = joinWorks(groups, name, keepFirst);
    const int count = int(history.size());
    if (count > 0) {
        QJsonObject request { { QStringLiteral("grupos"), fromGroups(groups) } };
        if (keepFirst)
            request.insert(QStringLiteral("primero"), true);
        addHistory(ChangeType::Group, count, count == 1 ? name : QString(),
            count == 1 ? history[0][QStringLiteral("o")].toInteger() : 0, { { QStringLiteral("grupos"), history } },
            request);
    }
    transaction.commit();
    return count;
}

QList<QList<qint64>> Store::joinableCopies(const QList<ConvertedCopy> &copies)
{
    QList<QList<qint64>> groups;
    QSet<qint64> used;
    for (const ConvertedCopy &copy : copies) {
        const std::optional<KnownFile> file = fileAt(copy.file);
        if (!file || !isLive(copy.workId))
            continue;
        const qint64 work = scalar(QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE f.id = ?"),
            { file->id }).toLongLong();
        // Con ficheros en otra colección ya es la copia de otro original, y al juntarla se juntarían los dos. Lo mismo
        // si dos originales han dado la misma.
        const bool elsewhere = scalar(QStringLiteral("SELECT 1 FROM edicion e JOIN fichero f ON f.edicion = e.id "
                                                     "WHERE e.obra = ? AND f.coleccion <> ?"),
            { work, file->collectionId }).isValid();
        if (work == 0 || work == copy.workId || elsewhere || used.contains(work))
            continue;
        // De la que no está apuntada solo se sabe que se llama igual: vale si no hay otro libro del que pueda ser.
        if (copy.known ? areDistinct(copy.workId, work) : likelyDuplicatesOf(work) != QList<qint64> { copy.workId })
            continue;
        used.insert(work);
        groups.append({ copy.workId, work });
    }
    return groups;
}

bool Store::mayBelongToAnother(const QString &file, qint64 workId)
{
    const std::optional<KnownFile> known = fileAt(file);
    const qint64 work = known ? workAt(file) : 0;
    if (work == 0 || work == workId)
        return false;
    // Junto a ficheros de otra colección, ya es la copia de otro original.
    if (scalar(QStringLiteral("SELECT 1 FROM edicion e JOIN fichero f ON f.edicion = e.id "
                              "WHERE e.obra = ? AND f.coleccion <> ?"),
            { work, known->collectionId }).isValid())
        return true;
    const QList<qint64> likely = likelyDuplicatesOf(work);
    return !likely.isEmpty() && likely != QList<qint64> { workId };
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

    // Si el libro de esta obra ya no está (se quitó su colección), el que se queda también vuelve a la suya: lo que se
    // corrigió aquí era del otro.
    const QVariant home = scalar(QStringLiteral("SELECT obra_previa FROM edicion WHERE id = ?"), { stays });
    const bool ownerGone = !home.isNull() && home.toLongLong() != workId && !isLive(home.toLongLong())
        && std::none_of(editions.cbegin(), editions.cend(),
            [&](const auto &e) { return e.second.isNull() || e.second.toLongLong() == workId; });
    if (ownerGone)
        editions.prepend({ stays, home });

    const QString added = scalar(QStringLiteral("SELECT incorporada FROM obra WHERE id = ?"), { workId }).toString();
    const QVariant principal = scalar(QStringLiteral("SELECT principal FROM obra WHERE id = ?"), { workId });
    QJsonArray moved, created, states, pairs;
    QList<qint64> works;
    if (!ownerGone)
        works << workId;
    for (const auto &[edition, previous] : std::as_const(editions)) {
        // Si vino de otra obra, vuelve a ella, con las correcciones que tuviera.
        const bool reusable = !previous.isNull() && previous.toLongLong() != workId
            && !isLive(previous.toLongLong());
        qint64 work = reusable ? previous.toLongLong() : 0;
        if (!work) {
            // Al rehacer, con el número que tuvo.
            work = run(QStringLiteral("INSERT INTO obra (id, titulo, titulo_orden, incorporada) VALUES (?, '', '', ?)"),
                { redoWorks_.isEmpty() ? QVariant() : QVariant(redoWorks_.takeFirst()), added });
            created.append(work);
        } else {
            states.append(snapshot(work, workFields())); // para poder deshacerlo
        }
        moved.append(QJsonArray { edition, workId,
            previous.isNull() ? QJsonValue() : QJsonValue(previous.toLongLong()) });
        run(QStringLiteral("UPDATE edicion SET obra = ?, obra_previa = NULL WHERE id = ?"), { work, edition });
        updateSorts(work);
        indexWork(work);
        // Lo que no esté corregido, como lo digan ahora las fuentes.
        refreshFromSources(work, workFields());
        works.append(work);
    }
    updateSorts(workId);
    indexWork(workId);
    // Separarlos es decir que no son el mismo: no se vuelven a proponer.
    const qint64 group = markDistinct(works, pairs);
    QJsonObject data { { QStringLiteral("o"), workId },
            { QStringLiteral("p"), principal.isNull() ? QJsonValue() : QJsonValue(principal.toLongLong()) },
            { QStringLiteral("e"), moved }, { QStringLiteral("n_obras"), created },
            { QStringLiteral("s"), states }, { QStringLiteral("d"), pairs } };
    if (group)
        data.insert(QStringLiteral("dg"), group);
    addHistory(ChangeType::Split, int(works.size()), workTitle(workId), workId, data,
        { { QStringLiteral("obras"), QJsonArray { workId } } });
    transaction.commit();
    return int(works.size());
}

int Store::rejectGroups(const QList<QList<qint64>> &groups)
{
    Transaction transaction(*this);
    QJsonArray pairs, marked;
    int count = 0;
    QString name;
    for (const QList<qint64> &group : groups) {
        QList<qint64> works;
        for (const qint64 id : group) {
            if (!works.contains(id) && isLive(id))
                works << id;
        }
        const qsizetype before = pairs.size();
        const qint64 number = works.size() > 1 ? markDistinct(works, pairs) : 0;
        if (number)
            marked.append(number);
        if (!number && pairs.size() == before)
            continue;
        if (++count == 1)
            name = workTitle(works.first());
    }
    if (count > 0)
        addHistory(ChangeType::Reject, count,
            count == 1 ? name : QString(), 0,
            { { QStringLiteral("d"), pairs }, { QStringLiteral("dg"), marked } }, { { QStringLiteral("grupos"), fromGroups(groups) } });
    transaction.commit();
    return count;
}

// --- Quitar los que sobran -------------------------------------------------------------------

QList<RepeatedBook> Store::repeatedBooks(const QList<QList<qint64>> &groups)
{
    const Snapshot snapshot(*this);
    QList<QList<qint64>> together = groups;
    if (groups.isEmpty()) {
        const QList<DuplicateGroup> all = duplicateGroups();
        for (const DuplicateGroup &group : all) {
            if (group.safe)
                together.append(group.workIds);
        }
        run(QStringLiteral("SELECT e.obra FROM fichero f CROSS JOIN edicion e ON e.id = f.edicion "
                           "WHERE f.estado = 'presente' GROUP BY e.obra HAVING count(*) > 1"),
            {}, [&](QSqlQuery &q) { together.append(QList<qint64> { q.value(0).toLongLong() }); });
    }

    // Un libro puede estar en más de un grupo: entonces es todo uno, salvo que el usuario haya dicho de dos de ellos que
    // no son el mismo.
    QHash<qint64, size_t> at;
    std::vector<QList<qint64>> members;
    for (const QList<qint64> &group : std::as_const(together)) {
        for (const qint64 work : group) {
            if (!at.contains(work)) {
                at.insert(work, members.size());
                members.push_back({ work });
            }
        }
    }
    UnionFind same(members.size());
    const bool anyDistinct
        = scalar(QStringLiteral("SELECT 1 FROM distinto UNION ALL SELECT 1 FROM distinto_grupo LIMIT 1")).isValid();
    for (const QList<qint64> &group : std::as_const(together)) {
        for (const qint64 work : group) {
            const size_t from = same.find(at.value(work));
            const size_t into = same.find(at.value(group.first()));
            if (from == into)
                continue;
            const auto apart = [&](qint64 a) {
                return std::any_of(members[into].cbegin(), members[into].cend(), [&](qint64 b) { return areDistinct(a, b); });
            };
            if (anyDistinct && std::any_of(members[from].cbegin(), members[from].cend(), apart))
                continue;
            same.join(from, into);
            members[same.find(into)] = members[from] + members[into];
        }
    }

    // De los volúmenes de un comprimido solo se cataloga el primero, que solo no es el libro.
    static const QRegularExpression volume(
        QStringLiteral("\\.part\\d{1,6}\\.rar$"), QRegularExpression::CaseInsensitiveOption);
    struct Found {
        RepeatedBook book;
        QString sort;
    };
    QHash<size_t, Found> found;
    // De una vez, recorriendo los ficheros: por libros habría que ir saltando por toda la tabla.
    run(QStringLiteral(
            "SELECT e.obra, f.id, f.coleccion, c.nombre || '/' || f.ruta, f.formato, f.tamano, f.huella_completa, "
            "e.idioma, CASE WHEN o.serie IS NOT NULL THEN o.posicion_serie END, "
            "f.portada <> '' OR f.firma_externa <> 0 OR f.formato IN ('cbz', 'cbr'), f.firma_externa <> 0, "
            "o.principal IS f.id, o.titulo, o.titulo_orden, c.de_convertidos, f.modificado, f.huella_rapida "
            "FROM fichero f CROSS JOIN edicion e ON e.id = f.edicion CROSS JOIN obra o ON o.id = e.obra "
            "CROSS JOIN coleccion c ON c.id = f.coleccion "
            "WHERE f.estado = 'presente' AND f.accesible = 1 AND c.disponible = 1 "
            "AND NOT EXISTS (SELECT 1 FROM incidencia i WHERE i.fichero = f.id) ORDER BY f.id"),
        {}, [&](QSqlQuery &q) {
            const auto it = at.constFind(q.value(0).toLongLong());
            if (it == at.constEnd())
                return;
            RepeatedFile file;
            file.path = q.value(3).toString();
            if (volume.match(file.path).hasMatch())
                return;
            file.id = q.value(1).toLongLong();
            file.collection = q.value(2).toLongLong();
            file.format = q.value(4).toString();
            file.size = q.value(5).toLongLong();
            if (!q.value(6).isNull())
                file.hash = static_cast<quint64>(q.value(6).toLongLong());
            file.language = q.value(7).toString();
            if (!q.value(8).isNull())
                file.position = q.value(8).toDouble();
            file.cover = q.value(9).toBool();
            file.external = q.value(10).toBool();
            file.principal = q.value(11).toBool();
            file.converted = q.value(14).toBool();
            file.stamp = { file.size, q.value(15).toLongLong(),
                q.value(16).isNull() ? std::nullopt : std::optional(static_cast<quint64>(q.value(16).toLongLong())) };
            Found &entry = found[same.find(*it)];
            if (entry.book.files.isEmpty()) {
                entry.book.title = q.value(12).toString();
                entry.sort = q.value(13).toString();
            }
            entry.book.files.append(file);
        });

    QList<Found> list;
    for (const Found &entry : std::as_const(found)) {
        if (entry.book.files.size() > 1)
            list.append(entry);
    }
    std::sort(list.begin(), list.end(), [](const Found &a, const Found &b) {
        return a.sort != b.sort ? a.sort < b.sort : a.book.files.first().id < b.book.files.first().id;
    });
    QList<RepeatedBook> books;
    books.reserve(list.size());
    for (const Found &entry : std::as_const(list))
        books.append(entry.book);
    return books;
}

int Store::discardFiles(const QList<Discarded> &files)
{
    Transaction transaction(*this);
    const auto workOf = [&](qint64 file) {
        return scalar(
            QStringLiteral("SELECT e.obra FROM fichero f JOIN edicion e ON e.id = f.edicion WHERE f.id = ?"), { file })
            .toLongLong();
    };
    QJsonArray gone, request;
    QList<QList<qint64>> pairs;
    int lost = 0;
    bool faulty = false;
    for (const auto &[discard, trashed] : files) {
        // Cómo estaba y qué le pasaba, para que al volver esté igual: `markMissing` lo olvida.
        QJsonArray issues;
        run(QStringLiteral("SELECT tipo, detalle, fecha FROM incidencia WHERE fichero = ? ORDER BY id"),
            { discard.file }, [&](QSqlQuery &q) {
                issues.append(QJsonArray { q.value(0).toString(), q.value(1).toString(), q.value(2).toString() });
            });
        qint64 work = 0;
        run(QStringLiteral("SELECT e.obra, f.coleccion, f.ruta, f.estado, f.reintentar, c.raiz, f.tamano, f.huella_rapida "
                           "FROM fichero f JOIN edicion e ON e.id = f.edicion JOIN coleccion c ON c.id = f.coleccion "
                           "WHERE f.id = ? AND f.estado <> 'desaparecido'"),
            { discard.file }, [&](QSqlQuery &q) {
                work = q.value(0).toLongLong();
                // De uno que se ha quedado vacío, el catálogo recuerda cómo era antes.
                const bool blank = discard.issue == IssueType::Empty;
                const std::optional<quint64> hash = blank || q.value(7).isNull()
                    ? std::nullopt
                    : std::optional(static_cast<quint64>(q.value(7).toLongLong()));
                gone.append(QJsonArray { discard.file, trashed, q.value(1).toLongLong(), q.value(2).toString(), work,
                    q.value(3).toString(), q.value(4).toInt(), issues,
                    trashed.isEmpty() ? QString() : QDir(q.value(5).toString()).relativeFilePath(trashed),
                    blank ? qint64(0) : q.value(6).toLongLong(), fromHash(hash) });
            });
        if (!work)
            continue;
        request.append(fromDiscard(discard));
        faulty = faulty || discard.reason == DiscardReason::Faulty;
        lost += trashed.isEmpty() ? 1 : 0;
        if (const qint64 other = workOf(discard.keeper); other && other != work)
            pairs.append({ other, work });
    }
    if (gone.isEmpty())
        return 0;

    // Los que se juntan con el mismo, de una vez.
    QHash<qint64, size_t> at;
    QList<qint64> works;
    for (const QList<qint64> &pair : std::as_const(pairs)) {
        for (const qint64 work : pair) {
            if (!at.contains(work)) {
                at.insert(work, size_t(works.size()));
                works.append(work);
            }
        }
    }
    UnionFind same(size_t(works.size()));
    for (const QList<qint64> &pair : std::as_const(pairs))
        same.join(at.value(pair[1]), at.value(pair[0]));
    QHash<size_t, qsizetype> groupAt;
    QList<QList<qint64>> groups;
    for (qsizetype i = 0; i < works.size(); ++i) {
        const size_t root = same.find(size_t(i));
        if (!groupAt.contains(root)) {
            groupAt.insert(root, groups.size());
            groups.append(QList<qint64>());
        }
        groups[groupAt.value(root)].append(works[i]);
    }
    QString name;
    const QJsonArray joined = joinWorks(groups, name);

    QSet<qint64> touched;
    for (const QJsonValue &entry : std::as_const(gone)) {
        const qint64 file = entry[0].toInteger();
        touched << workOf(file);
        markMissing(file);
    }
    const qint64 only = touched.size() == 1 ? *touched.cbegin() : 0;
    addHistory(faulty ? ChangeType::DiscardFaulty : ChangeType::Discard, int(gone.size()),
        only ? workTitle(only) : QString(), only,
        { { QStringLiteral("grupos"), joined }, { QStringLiteral("b"), gone }, { QStringLiteral("x"), lost } },
        { { QStringLiteral("ficheros"), request } });
    run(QStringLiteral("DELETE FROM quitando"));
    transaction.commit();
    return int(gone.size());
}

void Store::addPending(const Discarded &file)
{
    run(QStringLiteral("INSERT OR REPLACE INTO quitando (fichero, papelera, datos) VALUES (?, ?, ?)"),
        { file.discard.file, file.trashed.isNull() ? QStringLiteral("") : file.trashed,
            QString::fromUtf8(QJsonDocument(fromDiscard(file.discard)).toJson(QJsonDocument::Compact)) });
}

QList<Discarded> Store::pendingDiscards()
{
    QList<Discarded> files;
    run(QStringLiteral("SELECT papelera, datos FROM quitando ORDER BY fichero"), {}, [&](QSqlQuery &q) {
        files.append({ toDiscard(QJsonDocument::fromJson(q.value(1).toString().toUtf8()).array()), q.value(0).toString() });
    });
    return files;
}

void Store::forgetPending(const QList<qint64> &files)
{
    for (const qint64 file : files)
        run(QStringLiteral("DELETE FROM quitando WHERE fichero = ?"), { file });
}

QList<DiscardedFile> Store::discardedIn(qint64 changeId)
{
    QList<DiscardedFile> files;
    run(QStringLiteral(
            "SELECT j.value, c.raiz FROM historial h, json_each(h.datos, '$.b') j "
            "JOIN coleccion c ON c.id = json_extract(j.value, '$[2]') WHERE h.id = ? ORDER BY j.key"),
        { changeId }, [&](QSqlQuery &q) {
            const QJsonValue entry = QJsonDocument::fromJson(q.value(0).toString().toUtf8()).array();
            DiscardedFile file;
            file.file = entry[0].toInteger();
            file.trashed = entry[1].toString();
            file.trashedFromRoot = entry[8].toString();
            file.root = q.value(1).toString();
            file.path = file.root + QLatin1Char('/') + entry[3].toString();
            file.size = entry[9].toInteger(-1);
            file.quickHash = toHash(entry[10]);
            files.append(file);
        });
    // De una versión que no apuntaba cómo eran.
    for (DiscardedFile &file : files) {
        if (file.size >= 0)
            continue;
        if (const std::optional<KnownFile> known = knownFile(file.file)) {
            file.size = known->size;
            file.quickHash = known->quickHash;
        }
    }
    return files;
}

QList<Discard> Store::discardsToRedo(qint64 undoneId)
{
    QList<Discard> discards;
    // Los que no volvieron al deshacerlo ya están quitados.
    run(QStringLiteral(
            "SELECT j.value FROM deshecho d, json_each(d.datos, '$.r.ficheros') j "
            "JOIN fichero f ON f.id = json_extract(j.value, '$[0]') "
            "WHERE d.id = ? AND f.estado <> 'desaparecido' ORDER BY j.key"),
        { undoneId }, [&](QSqlQuery &q) {
            discards.append(toDiscard(QJsonDocument::fromJson(q.value(0).toString().toUtf8()).array()));
        });
    return discards;
}

} // namespace libros
