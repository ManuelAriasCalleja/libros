#include "libros/Edit.hpp"
#include "libros/Text.hpp"

#include <QHash>

#include <algorithm>
#include <numeric>
#include <vector>

namespace libros {

namespace {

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

// «a b ferran» y «ana b ferran»: mismo apellido, y cada nombre es igual o es la inicial del
// otro. Con todo iniciales no se compromete: hay demasiadas personas con las mismas.
bool initialsMatch(const QStringList &a, const QStringList &b)
{
    if (a.size() != b.size() || a.size() < 2 || a.last() != b.last() || a.last().size() < 3)
        return false;
    bool abbreviated = false;
    for (qsizetype i = 0; i + 1 < a.size(); ++i) {
        if (a[i] == b[i])
            continue;
        const QString &shortest = a[i].size() < b[i].size() ? a[i] : b[i];
        const QString &longest = a[i].size() < b[i].size() ? b[i] : a[i];
        if (shortest.size() != 1 || !longest.startsWith(shortest))
            return false;
        abbreviated = true;
    }
    const auto onlyInitials = [](const QStringList &words) {
        return std::all_of(words.cbegin(), words.cend() - 1, [](const QString &w) { return w.size() == 1; });
    };
    // Dos iniciales y apellido ya identifican; una sola («J. Pérez»), no.
    return abbreviated && !((onlyInitials(a) || onlyInitials(b)) && a.size() < 3);
}

// Una letra de más, de menos o cambiada, o unas pocas cambiadas de sitio («Grabiel»).
bool oneTypo(const QString &a, const QString &b)
{
    const qsizetype n = a.size(), m = b.size();
    if (std::abs(n - m) > 1)
        return false;
    qsizetype start = 0;
    while (start < n && start < m && a[start] == b[start])
        ++start;
    qsizetype end = 0;
    while (end < n - start && end < m - start && a[n - 1 - end] == b[m - 1 - end])
        ++end;
    const qsizetype da = n - start - end, db = m - start - end;
    // Una cifra distinta no es una errata: «Tomo 1» y «Tomo 2».
    const auto hasDigit = [](const QString &s) {
        return std::any_of(s.cbegin(), s.cend(), [](QChar c) { return c.isDigit(); });
    };
    if (hasDigit(a.mid(start, da)) || hasDigit(b.mid(start, db)))
        return false;
    if (da <= 1 && db <= 1)
        return true;
    if (da != db || da > 4)
        return false;
    QString x = a.mid(start, da), y = b.mid(start, db);
    std::sort(x.begin(), x.end());
    std::sort(y.begin(), y.end());
    return x == y;
}

} // namespace

QList<QList<qint64>> similarAuthors(const QList<AuthorInfo> &authors)
{
    const auto count = size_t(authors.size());
    std::vector<QStringList> words(count);
    std::vector<QString> keys(count);
    UnionFind groups(count);

    QHash<QString, size_t> bySorted;      // las mismas palabras, en cualquier orden
    QHash<QString, QList<size_t>> byName; // para comparar solo con los del mismo apellido
    QHash<QString, QList<size_t>> byHead; // o con los que empiezan igual
    for (size_t i = 0; i < count; ++i) {
        keys[i] = fold(authors[qsizetype(i)].name);
        words[i] = keys[i].split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (words[i].size() < 2)
            continue; // con una sola palabra cualquier parecido es casual
        QStringList sorted = words[i];
        std::sort(sorted.begin(), sorted.end());
        const QString key = sorted.join(QLatin1Char(' '));
        if (const auto it = bySorted.constFind(key); it != bySorted.constEnd())
            groups.join(i, *it);
        else
            bySorted.insert(key, i);
        byName[words[i].last()].append(i);
        if (keys[i].size() >= 9) {
            byHead[keys[i].left(4)].append(i);
            byHead[QLatin1Char('$') + keys[i].right(4)].append(i);
        }
    }
    for (const QList<size_t> &same : std::as_const(byName)) {
        for (qsizetype i = 0; i < same.size() && same.size() < 500; ++i) {
            for (qsizetype j = i + 1; j < same.size(); ++j) {
                if (initialsMatch(words[same[i]], words[same[j]]))
                    groups.join(same[i], same[j]);
            }
        }
    }
    // Una errata deja intacto el principio o el final.
    for (const QList<size_t> &near : std::as_const(byHead)) {
        for (qsizetype i = 0; i < near.size() && near.size() < 2000; ++i) {
            for (qsizetype j = i + 1; j < near.size(); ++j) {
                if (oneTypo(keys[near[i]], keys[near[j]]))
                    groups.join(near[i], near[j]);
            }
        }
    }

    QHash<size_t, QList<qint64>> members;
    for (size_t i = 0; i < count; ++i) {
        if (words[i].size() >= 2)
            members[groups.find(i)].append(authors[qsizetype(i)].id);
    }
    QList<QList<qint64>> out;
    for (const QList<qint64> &group : std::as_const(members)) {
        if (group.size() > 1)
            out.append(group);
    }
    // En el orden en que vienen los autores, para que la lista no baile.
    QHash<qint64, qsizetype> order;
    for (qsizetype i = 0; i < authors.size(); ++i)
        order.insert(authors[i].id, i);
    std::sort(out.begin(), out.end(),
        [&](const auto &a, const auto &b) { return order.value(a.first()) < order.value(b.first()); });
    return out;
}

} // namespace libros
