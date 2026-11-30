// Las correcciones del usuario y su historial: la parte del almacén que las guarda y las deshace.

#include "libros/Errors.hpp"
#include "libros/Resolve.hpp"
#include "libros/Store.hpp"
#include "libros/Text.hpp"
#include "libros/Values.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlQuery>

#include <array>

namespace libros {

namespace {

constexpr int maxHistory = 100;

const QString titulo = QStringLiteral("titulo");
const QString autores = QStringLiteral("autores");
const QString serie = QStringLiteral("serie");
const QString descripcion = QStringLiteral("descripcion");
const QString etiquetas = QStringLiteral("etiquetas");
const QString idioma = QStringLiteral("idioma");
const QString editorial = QStringLiteral("editorial");
const QString fecha = QStringLiteral("fecha");
const QString isbn = QStringLiteral("isbn");

const QStringList &allFields()
{
    static const QStringList fields { titulo, autores, serie, descripcion, etiquetas, idioma, editorial, fecha, isbn };
    return fields;
}

// Estos son de la edición; los demás, de la obra.
bool isEditionField(const QString &field)
{
    return field == idioma || field == editorial || field == fecha || field == isbn;
}

struct TypeName {
    ChangeType type;
    const char *name;
};

constexpr std::array<TypeName, 8> typeNames { {
    { ChangeType::Edit, "corregir" },
    { ChangeType::Confirm, "confirmar" },
    { ChangeType::Reset, "restaurar" },
    { ChangeType::Group, "agrupar" },
    { ChangeType::Split, "separar" },
    { ChangeType::Reject, "distintos" },
    { ChangeType::MergeAuthors, "fusionar_autores" },
    { ChangeType::RenameAuthor, "renombrar_autor" },
} };

QString typeCode(ChangeType type)
{
    for (const TypeName &t : typeNames) {
        if (t.type == type)
            return QString::fromLatin1(t.name);
    }
    return {};
}

std::optional<ChangeType> typeFrom(const QString &code)
{
    for (const TypeName &t : typeNames) {
        if (code == QLatin1String(t.name))
            return t.type;
    }
    return std::nullopt;
}

// Los identificadores caben de sobra en un número de JSON (hasta 2^53).
qint64 toId(const QJsonValue &value) { return value.toInteger(); }
QJsonValue idOrNull(const QVariant &value)
{
    return value.isNull() ? QJsonValue() : QJsonValue(value.toLongLong());
}
QVariant variantOrNull(const QJsonValue &value)
{
    return value.isNull() || value.isUndefined() ? QVariant() : QVariant(value.toInteger());
}

QString now() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODate); }

} // namespace

// --- De dónde salen los datos de una obra ---------------------------------------------------

bool Store::isLive(qint64 workId)
{
    return scalar(QStringLiteral("SELECT 1 FROM edicion WHERE obra = ?"), { workId }).isValid();
}

qint64 Store::primaryFile(qint64 workId)
{
    return scalar(QStringLiteral("SELECT f.id FROM edicion e JOIN fichero f ON f.edicion = e.id "
                                 "JOIN obra o ON o.id = e.obra WHERE e.obra = ? "
                                 "ORDER BY (f.id IS o.principal) DESC, f.id LIMIT 1"),
        { workId })
        .toLongLong();
}

qint64 Store::primaryEdition(qint64 workId)
{
    const QVariant edition = scalar(
        QStringLiteral("SELECT f.edicion FROM edicion e JOIN fichero f ON f.edicion = e.id "
                       "JOIN obra o ON o.id = e.obra WHERE e.obra = ? "
                       "ORDER BY (f.id IS o.principal) DESC, f.id LIMIT 1"),
        { workId });
    return edition.isValid()
        ? edition.toLongLong()
        : scalar(QStringLiteral("SELECT min(id) FROM edicion WHERE obra = ?"), { workId }).toLongLong();
}

BookMetadata Store::extracted(qint64 fileId, const QString &source)
{
    BookMetadata m;
    run(QStringLiteral("SELECT campo, valor FROM metadato_extraido WHERE fichero = ? AND fuente = ? ORDER BY orden"),
        { fileId, source }, [&](QSqlQuery &q) {
            const QString field = q.value(0).toString();
            const QString value = q.value(1).toString();
            if (field == titulo)
                m.title = value;
            else if (field == QLatin1String("autor"))
                m.contributors.append({ value, {}, Role::Author });
            else if (field == QLatin1String("traductor"))
                m.contributors.append({ value, {}, Role::Translator });
            else if (field == QLatin1String("ilustrador"))
                m.contributors.append({ value, {}, Role::Illustrator });
            else if (field == serie)
                m.series = value;
            else if (field == QLatin1String("posicion_serie"))
                m.seriesIndex = value.toDouble();
            else if (field == idioma)
                m.language = value;
            else if (field == isbn)
                m.isbn = value;
            else if (field == editorial)
                m.publisher = value;
            else if (field == fecha)
                m.date = value;
            else if (field == descripcion)
                m.description = value;
            else if (field == QLatin1String("etiqueta"))
                m.tags << value;
            else if (field == QLatin1String("contenido"))
                m.contents << value;
            else if (field == QLatin1String("valoracion"))
                m.rating = value.toInt();
            else if (field == QLatin1String("indicio"))
                m.weak = true;
        });
    return m;
}

std::optional<ResolvedBook> Store::resolveStored(qint64 workId)
{
    const qint64 file = primaryFile(workId);
    if (!file)
        return std::nullopt;
    QString path, external;
    run(QStringLiteral("SELECT f.ruta, coalesce((SELECT fuente FROM metadato_extraido WHERE fichero = f.id "
                       "AND fuente <> 'fichero' LIMIT 1), '') FROM fichero f WHERE f.id = ?"),
        { file }, [&](QSqlQuery &q) {
            path = q.value(0).toString();
            external = q.value(1).toString();
        });
    return resolveBook(extracted(file, QStringLiteral("fichero")),
        external.isEmpty() ? std::nullopt : std::optional(extracted(file, external)), external, path,
        [this](const QString &key) { return isKnownAuthor(key); });
}

// Cambia si cambia lo que dicen las fuentes: entonces, al deshacer, lo que no estaba corregido
// se toma de ellas y no de lo que había (M-3).
QString Store::sourceSignature(qint64 workId)
{
    return scalar(QStringLiteral("SELECT f.id || ':' || f.tamano || ':' || f.modificado || ':' || f.firma_externa "
                                 "|| ':' || f.version_lector FROM fichero f WHERE f.id = ?"),
        { primaryFile(workId) })
        .toString();
}

// --- Campo a campo ---------------------------------------------------------------------------

QJsonValue Store::readField(qint64 workId, const QString &field)
{
    if (isEditionField(field))
        return scalar(QStringLiteral("SELECT %1 FROM edicion WHERE id = ?").arg(field), { primaryEdition(workId) })
            .toString();
    if (field == titulo || field == descripcion)
        return scalar(QStringLiteral("SELECT %1 FROM obra WHERE id = ?").arg(field), { workId }).toString();
    if (field == serie) {
        QJsonObject value;
        run(QStringLiteral("SELECT serie, posicion_serie FROM obra WHERE id = ?"), { workId }, [&](QSqlQuery &q) {
            value.insert(QStringLiteral("s"), idOrNull(q.value(0)));
            value.insert(
                QStringLiteral("p"), q.value(1).isNull() ? QJsonValue() : QJsonValue(q.value(1).toDouble()));
        });
        return value;
    }
    QJsonArray rows;
    if (field == autores) {
        run(QStringLiteral("SELECT autor, papel, orden FROM obra_autor WHERE obra = ? ORDER BY orden, autor"),
            { workId }, [&](QSqlQuery &q) {
                rows.append(QJsonArray { q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toInt() });
            });
    } else {
        run(QStringLiteral("SELECT etiqueta, origen FROM obra_etiqueta WHERE obra = ? ORDER BY etiqueta"), { workId },
            [&](QSqlQuery &q) { rows.append(QJsonArray { q.value(0).toLongLong(), q.value(1).toString() }); });
    }
    return rows;
}

void Store::writeField(qint64 workId, const QString &field, const QJsonValue &value)
{
    if (isEditionField(field)) {
        run(QStringLiteral("UPDATE edicion SET %1 = ? WHERE id = ?").arg(field),
            { value.toString(QStringLiteral("")), primaryEdition(workId) });
        if (field == fecha)
            run(QStringLiteral("UPDATE obra SET fecha_orden = coalesce((SELECT max(e.fecha) FROM edicion e "
                               "WHERE e.obra = obra.id), '') WHERE id = ?"),
                { workId });
    } else if (field == titulo) {
        const QString language = readField(workId, idioma).toString();
        run(QStringLiteral("UPDATE obra SET titulo = ?, titulo_orden = ? WHERE id = ?"),
            { value.toString(), titleSortKey(value.toString(), language), workId });
    } else if (field == descripcion) {
        run(QStringLiteral("UPDATE obra SET descripcion = ? WHERE id = ?"),
            { value.toString(QStringLiteral("")), workId });
    } else if (field == serie) {
        const QVariant id = variantOrNull(value[QStringLiteral("s")]);
        const QJsonValue position = value[QStringLiteral("p")];
        const QString name = id.isNull()
            ? QString()
            : scalar(QStringLiteral("SELECT nombre FROM serie WHERE id = ?"), { id }).toString();
        run(QStringLiteral("UPDATE obra SET serie = ?, serie_orden = ?, posicion_serie = ? WHERE id = ?"),
            { id, id.isNull() ? QVariant() : QVariant(fold(name)),
                position.isDouble() ? QVariant(position.toDouble()) : QVariant(), workId });
    } else if (field == autores) {
        run(QStringLiteral("DELETE FROM obra_autor WHERE obra = ?"), { workId });
        const QJsonArray rows = value.toArray();
        for (const QJsonValue &row : rows)
            run(QStringLiteral("INSERT OR IGNORE INTO obra_autor (obra, autor, papel, orden) VALUES (?, ?, ?, ?)"),
                { workId, toId(row[0]), row[1].toString(), row[2].toInt() });
        updateAuthorSort(workId);
    } else if (field == etiquetas) {
        run(QStringLiteral("DELETE FROM obra_etiqueta WHERE obra = ?"), { workId });
        const QJsonArray rows = value.toArray();
        for (const QJsonValue &row : rows)
            run(QStringLiteral("INSERT OR IGNORE INTO obra_etiqueta (obra, etiqueta, origen) VALUES (?, ?, ?)"),
                { workId, toId(row[0]), row[1].toString() });
    }
}

bool Store::isFieldCorrected(qint64 workId, const QString &field)
{
    return isEditionField(field) ? isCorrected(QStringLiteral("edicion"), primaryEdition(workId), field)
                                 : isCorrected(QStringLiteral("obra"), workId, field);
}

void Store::setFieldCorrected(qint64 workId, const QString &field, bool corrected)
{
    const QString column = isEditionField(field) ? QStringLiteral("edicion") : QStringLiteral("obra");
    const qint64 id = isEditionField(field) ? primaryEdition(workId) : workId;
    run(QStringLiteral("DELETE FROM correccion WHERE %1 = ? AND campo = ?").arg(column), { id, field });
    if (corrected)
        run(QStringLiteral("INSERT INTO correccion (%1, campo) VALUES (?, ?)").arg(column), { id, field });
}

QJsonValue Store::resolvedField(const ResolvedBook &book, const QString &field)
{
    const BookMetadata &m = book.current;
    if (field == titulo)
        return book.title;
    if (field == descripcion)
        return m.description;
    if (field == idioma)
        return m.language;
    if (field == editorial)
        return m.publisher;
    if (field == fecha)
        return m.date;
    if (field == isbn)
        return m.isbn;
    if (field == serie) {
        return QJsonObject {
            { QStringLiteral("s"), book.series.isEmpty() ? QJsonValue() : QJsonValue(seriesId(book.series)) },
            { QStringLiteral("p"), book.seriesIndex ? QJsonValue(*book.seriesIndex) : QJsonValue() },
        };
    }
    QJsonArray rows;
    if (field == autores) {
        int order = 0;
        for (const auto &[name, role] : book.people) {
            const QString code = role == Role::Translator ? QStringLiteral("traductor")
                : role == Role::Illustrator               ? QStringLiteral("ilustrador")
                                                          : QStringLiteral("autor");
            rows.append(QJsonArray { authorId(name), code, order++ });
        }
    } else {
        for (const QString &tag : m.tags)
            rows.append(QJsonArray { tagId(tag), QStringLiteral("fichero") });
    }
    return rows;
}

void Store::updateIncomplete(qint64 workId, bool incomplete)
{
    run(QStringLiteral("UPDATE obra SET datos_incompletos = ? WHERE id = ?"), { incomplete ? 1 : 0, workId });
}

void Store::updateAuthorSort(qint64 workId)
{
    const QString name = scalar(QStringLiteral("SELECT a.nombre_orden FROM obra_autor oa JOIN autor a "
                                               "ON a.id = oa.autor WHERE oa.obra = ? AND oa.papel = 'autor' "
                                               "ORDER BY oa.orden LIMIT 1"),
        { workId })
                             .toString();
    run(QStringLiteral("UPDATE obra SET autor_orden = ? WHERE id = ?"), { fold(name), workId });
}

QString Store::workTitle(qint64 workId)
{
    return scalar(QStringLiteral("SELECT titulo FROM obra WHERE id = ?"), { workId }).toString();
}

QJsonObject Store::snapshot(qint64 workId, const QStringList &fields)
{
    QJsonObject values;
    for (const QString &field : fields) {
        values.insert(field,
            QJsonObject { { QStringLiteral("v"), readField(workId, field) },
                { QStringLiteral("c"), isFieldCorrected(workId, field) } });
    }
    return { { QStringLiteral("id"), workId }, { QStringLiteral("firma"), sourceSignature(workId) },
        { QStringLiteral("inc"),
            scalar(QStringLiteral("SELECT datos_incompletos FROM obra WHERE id = ?"), { workId }).toInt() },
        { QStringLiteral("campos"), values } };
}

void Store::restore(const QJsonObject &state)
{
    const qint64 workId = toId(state[QStringLiteral("id")]);
    if (!scalar(QStringLiteral("SELECT 1 FROM obra WHERE id = ?"), { workId }).isValid())
        return;
    const bool same = state[QStringLiteral("firma")].toString() == sourceSignature(workId);
    const std::optional<ResolvedBook> resolved = same ? std::nullopt : resolveStored(workId);
    const QJsonObject values = state[QStringLiteral("campos")].toObject();
    // El idioma, antes que el título: de él depende el artículo que se salta al ordenar.
    for (const QString &field : { idioma, titulo, autores, serie, descripcion, etiquetas, editorial, fecha, isbn }) {
        if (!values.contains(field))
            continue;
        const QJsonObject value = values[field].toObject();
        const bool corrected = value[QStringLiteral("c")].toBool();
        writeField(workId, field,
            !corrected && resolved ? resolvedField(*resolved, field) : value[QStringLiteral("v")]);
        setFieldCorrected(workId, field, corrected);
    }
    const bool incomplete = resolved
        ? (resolved->missingTitle && !isFieldCorrected(workId, titulo))
            || (resolved->missingAuthor && !isFieldCorrected(workId, autores))
        : state[QStringLiteral("inc")].toInt() != 0;
    updateIncomplete(workId, incomplete);
    indexWork(workId);
}

// --- Historial -------------------------------------------------------------------------------

void Store::addHistory(ChangeType type, int count, const QString &name, qint64 work, const QJsonObject &data)
{
    QJsonObject all = data;
    all.insert(QStringLiteral("n"), count);
    all.insert(QStringLiteral("t"), name);
    all.insert(QStringLiteral("w"), work);
    run(QStringLiteral("INSERT INTO historial (fecha, tipo, datos) VALUES (?, ?, ?)"),
        { now(), typeCode(type), QString::fromUtf8(QJsonDocument(all).toJson(QJsonDocument::Compact)) });
    run(QStringLiteral("DELETE FROM historial WHERE id <= (SELECT max(id) FROM historial) - %1").arg(maxHistory));
}

void Store::clearHistory() { run(QStringLiteral("DELETE FROM historial")); }

std::optional<Change> Store::lastChange()
{
    std::optional<Change> change;
    run(QStringLiteral("SELECT id, tipo, json_extract(datos, '$.n'), json_extract(datos, '$.t'), "
                       "coalesce(json_extract(datos, '$.w'), 0) FROM historial "
                       "ORDER BY id DESC LIMIT 1"),
        {}, [&](QSqlQuery &q) {
            if (const auto type = typeFrom(q.value(1).toString()))
                change = Change { q.value(0).toLongLong(), *type, q.value(2).toInt(), q.value(3).toString(),
                    q.value(4).toLongLong() };
        });
    return change;
}

std::optional<Change> Store::undo()
{
    Transaction transaction(*this);
    const std::optional<Change> change = lastChange();
    if (!change)
        return change;
    const QJsonObject data
        = QJsonDocument::fromJson(
            scalar(QStringLiteral("SELECT datos FROM historial WHERE id = ?"), { change->id }).toString().toUtf8())
              .object();

    QSet<qint64> touched;
    const auto moveBack = [&](const QJsonValue &group) {
        const QJsonArray editions = group[QStringLiteral("e")].toArray();
        for (const QJsonValue &e : editions) {
            const qint64 work = toId(e[1]);
            const qint64 from
                = scalar(QStringLiteral("SELECT obra FROM edicion WHERE id = ?"), { toId(e[0]) }).toLongLong();
            if (!from || !scalar(QStringLiteral("SELECT 1 FROM obra WHERE id = ?"), { work }).isValid())
                continue;
            run(QStringLiteral("UPDATE edicion SET obra = ?, obra_previa = ? WHERE id = ?"),
                { work, variantOrNull(e[2]), toId(e[0]) });
            touched << from << work;
        }
        const qint64 work = toId(group[QStringLiteral("o")]);
        const QVariant principal = variantOrNull(group[QStringLiteral("p")]);
        // El fichero puede haber dejado de existir.
        run(QStringLiteral("UPDATE obra SET principal = (SELECT id FROM fichero WHERE id = ?) WHERE id = ?"),
            { principal, work });
        touched << work;
    };

    switch (change->type) {
    case ChangeType::Edit:
    case ChangeType::Confirm:
    case ChangeType::Reset: {
        const QJsonArray works = data[QStringLiteral("obras")].toArray();
        for (const QJsonValue &work : works)
            restore(work.toObject());
        break;
    }
    case ChangeType::Group: {
        // Al revés de como se hicieron, por si un libro estaba en dos grupos.
        const QJsonArray groups = data[QStringLiteral("grupos")].toArray();
        for (qsizetype i = groups.size() - 1; i >= 0; --i)
            moveBack(groups[i]);
        break;
    }
    case ChangeType::Split: {
        moveBack(data);
        const QJsonArray pairs = data[QStringLiteral("d")].toArray();
        for (const QJsonValue &pair : pairs)
            run(QStringLiteral("DELETE FROM distinto WHERE menor = ? AND mayor = ?"), { toId(pair[0]), toId(pair[1]) });
        const QJsonArray states = data[QStringLiteral("s")].toArray();
        for (const QJsonValue &state : states)
            restore(state.toObject());
        const QJsonArray created = data[QStringLiteral("n_obras")].toArray();
        for (const QJsonValue &work : created) {
            run(QStringLiteral("DELETE FROM obra WHERE id = ? AND NOT EXISTS "
                               "(SELECT 1 FROM edicion e WHERE e.obra = obra.id)"),
                { toId(work) });
            touched.remove(toId(work));
        }
        break;
    }
    case ChangeType::Reject: {
        const QJsonArray pairs = data[QStringLiteral("d")].toArray();
        for (const QJsonValue &pair : pairs)
            run(QStringLiteral("DELETE FROM distinto WHERE menor = ? AND mayor = ?"), { toId(pair[0]), toId(pair[1]) });
        break;
    }
    case ChangeType::MergeAuthors: {
        const qint64 into = toId(data[QStringLiteral("a")]);
        const QJsonArray others = data[QStringLiteral("otros")].toArray();
        for (const QJsonValue &other : others) {
            const qint64 id = toId(other[QStringLiteral("id")]);
            const QJsonArray aliases = other[QStringLiteral("alias")].toArray();
            for (const QJsonValue &alias : aliases)
                run(QStringLiteral("UPDATE autor_alias SET autor = ? WHERE clave = ? AND autor = ?"),
                    { id, alias.toString(), into });
            const QJsonArray links = other[QStringLiteral("obras")].toArray();
            for (const QJsonValue &link : links) {
                const qint64 work = toId(link[0]);
                const QString role = link[1].toString();
                // [3]: en esa obra ya estaban los dos, y hay que dejarlos a los dos.
                if (!link[3].toBool()) {
                    const bool still = scalar(QStringLiteral("SELECT 1 FROM obra_autor WHERE obra = ? AND papel = ? "
                                                             "AND autor = ?"),
                        { work, role, into })
                                           .isValid();
                    if (!still)
                        continue; // la obra ya no está, o ya no es de ese autor
                    run(QStringLiteral("DELETE FROM obra_autor WHERE obra = ? AND papel = ? AND autor = ?"),
                        { work, role, into });
                } else if (!scalar(QStringLiteral("SELECT 1 FROM obra WHERE id = ?"), { work }).isValid()) {
                    continue;
                }
                run(QStringLiteral("INSERT OR IGNORE INTO obra_autor (obra, papel, autor, orden) VALUES (?, ?, ?, ?)"),
                    { work, role, id, link[2].toInt() });
            }
            reindexAuthorWorks(id);
        }
        reindexAuthorWorks(into);
        break;
    }
    case ChangeType::RenameAuthor: {
        const qint64 id = toId(data[QStringLiteral("a")]);
        run(QStringLiteral("UPDATE autor SET nombre = ?, nombre_orden = ? WHERE id = ?"),
            { data[QStringLiteral("nombre")].toString(), data[QStringLiteral("orden")].toString(), id });
        if (data.contains(QStringLiteral("alias")))
            run(QStringLiteral("DELETE FROM autor_alias WHERE clave = ? AND autor = ?"),
                { data[QStringLiteral("alias")].toString(), id });
        reindexAuthorWorks(id);
        break;
    }
    }

    for (const qint64 work : std::as_const(touched)) {
        writeField(work, fecha, readField(work, fecha)); // recalcula la fecha por la que se ordena
        indexWork(work);
    }
    run(QStringLiteral("DELETE FROM historial WHERE id = ?"), { change->id });
    transaction.commit();
    return change;
}

// --- Correcciones ----------------------------------------------------------------------------

int Store::editBooks(const QList<qint64> &workIds, const BookEdit &edit)
{
    BookEdit clean = edit;
    if (clean.title) {
        clean.title = clean.title->simplified();
        if (clean.title->isEmpty())
            throw Error(QCoreApplication::translate("Store", "El título no puede quedar vacío."));
    }
    if (clean.isbn && !clean.isbn->trimmed().isEmpty()) {
        clean.isbn = normalizeIsbn(*clean.isbn);
        if (clean.isbn->isEmpty())
            throw Error(QCoreApplication::translate(
                "Store", "Ese ISBN no es válido. Compruébalo, o deja la casilla vacía."));
    }
    if (clean.date && !clean.date->trimmed().isEmpty()) {
        clean.date = normalizeDate(*clean.date);
        if (clean.date->isEmpty())
            throw Error(QCoreApplication::translate(
                "Store", "La fecha tiene que ser un año, como 1985, o una fecha completa, como 1985-04-23."));
    }

    Transaction transaction(*this);
    QJsonArray before;
    for (const qint64 workId : workIds) {
        if (!isLive(workId))
            continue;
        QList<std::pair<QString, QJsonValue>> changes;
        const auto change = [&](const QString &field, const QJsonValue &value) {
            if (readField(workId, field) != value)
                changes.append({ field, value });
        };
        if (clean.title)
            change(titulo, *clean.title);
        if (clean.language)
            change(idioma, clean.language->trimmed());
        if (clean.publisher)
            change(editorial, clean.publisher->simplified());
        if (clean.date)
            change(fecha, clean.date->trimmed());
        if (clean.isbn)
            change(isbn, clean.isbn->trimmed());
        if (clean.description)
            change(descripcion, clean.description->trimmed());
        if (clean.authors) {
            QJsonArray rows;
            QSet<qint64> seen;
            int order = 0;
            for (const QString &name : *clean.authors) {
                const AuthorName author = parseAuthor(name);
                if (author.isEmpty())
                    continue;
                const qint64 id = authorId(author);
                if (!seen.contains(id))
                    rows.append(QJsonArray { id, QStringLiteral("autor"), order++ });
                seen << id;
            }
            const QJsonArray current = readField(workId, autores).toArray();
            QJsonArray currentAuthors;
            for (const QJsonValue &row : current) {
                if (row[1].toString() == QLatin1String("autor"))
                    currentAuthors.append(row[0]);
                else
                    rows.append(QJsonArray { row[0], row[1], order++ });
            }
            QJsonArray newAuthors;
            for (const QJsonValue &row : std::as_const(rows)) {
                if (row[1].toString() == QLatin1String("autor"))
                    newAuthors.append(row[0]);
            }
            if (newAuthors != currentAuthors)
                changes.append({ autores, rows });
        }
        if (clean.series || clean.seriesIndex) {
            QJsonObject value = readField(workId, serie).toObject();
            if (clean.series) {
                const QString name = clean.series->simplified();
                value[QStringLiteral("s")] = name.isEmpty() ? QJsonValue() : QJsonValue(seriesId(name));
            }
            if (clean.seriesIndex)
                value[QStringLiteral("p")] = *clean.seriesIndex ? QJsonValue(**clean.seriesIndex) : QJsonValue();
            if (value[QStringLiteral("s")].isNull())
                value[QStringLiteral("p")] = QJsonValue(); // sin serie no hay número
            change(serie, value);
        }
        if (clean.tags || !clean.addTags.isEmpty() || !clean.removeTags.isEmpty()) {
            const QJsonArray current = readField(workId, etiquetas).toArray();
            QHash<qint64, QString> origin;
            for (const QJsonValue &row : current)
                origin.insert(toId(row[0]), row[1].toString());
            QList<qint64> wanted;
            const auto add = [&](const QString &name) {
                const QString tag = name.simplified();
                if (tag.isEmpty())
                    return;
                const qint64 id = tagId(tag);
                if (!wanted.contains(id))
                    wanted << id;
            };
            if (clean.tags) {
                for (const QString &name : *clean.tags)
                    add(name);
            } else {
                for (const QJsonValue &row : current)
                    wanted << toId(row[0]);
                for (const QString &name : clean.addTags)
                    add(name);
                for (const QString &name : clean.removeTags) {
                    if (!name.simplified().isEmpty())
                        wanted.removeAll(tagId(name.simplified()));
                }
            }
            std::sort(wanted.begin(), wanted.end());
            QJsonArray rows;
            for (const qint64 id : std::as_const(wanted))
                rows.append(QJsonArray { id, origin.value(id, QStringLiteral("usuario")) });
            change(etiquetas, rows);
        }
        if (changes.isEmpty())
            continue;

        QStringList fields;
        for (const auto &c : std::as_const(changes))
            fields << c.first;
        before.append(snapshot(workId, fields));
        for (const auto &[field, value] : std::as_const(changes)) {
            writeField(workId, field, value);
            setFieldCorrected(workId, field, true);
        }
        if (fields.contains(titulo) || fields.contains(autores)) {
            if (const auto resolved = resolveStored(workId))
                updateIncomplete(workId,
                    (resolved->missingTitle && !isFieldCorrected(workId, titulo))
                        || (resolved->missingAuthor && !isFieldCorrected(workId, autores)));
        }
        indexWork(workId);
    }
    if (!before.isEmpty()) {
        const int count = int(before.size());
        addHistory(ChangeType::Edit, count, count == 1 ? workTitle(toId(before[0][QStringLiteral("id")])) : QString(),
            count == 1 ? toId(before[0][QStringLiteral("id")]) : 0,
            { { QStringLiteral("obras"), before } });
    }
    transaction.commit();
    return int(before.size());
}

int Store::confirmBooks(const QList<qint64> &workIds)
{
    Transaction transaction(*this);
    QJsonArray before;
    for (const qint64 workId : workIds) {
        if (!isLive(workId)
            || scalar(QStringLiteral("SELECT datos_incompletos FROM obra WHERE id = ?"), { workId }).toInt() != 1)
            continue;
        before.append(snapshot(workId, { titulo, autores }));
        setFieldCorrected(workId, titulo, true);
        setFieldCorrected(workId, autores, true);
        updateIncomplete(workId, false);
    }
    if (!before.isEmpty()) {
        const int count = int(before.size());
        addHistory(ChangeType::Confirm, count,
            count == 1 ? workTitle(toId(before[0][QStringLiteral("id")])) : QString(),
            count == 1 ? toId(before[0][QStringLiteral("id")]) : 0,
            { { QStringLiteral("obras"), before } });
    }
    transaction.commit();
    return int(before.size());
}

int Store::resetBooks(const QList<qint64> &workIds)
{
    Transaction transaction(*this);
    QJsonArray before;
    for (const qint64 workId : workIds) {
        if (!isLive(workId))
            continue;
        QStringList fields;
        for (const QString &field : allFields()) {
            if (isFieldCorrected(workId, field))
                fields << field;
        }
        const std::optional<ResolvedBook> resolved = fields.isEmpty() ? std::nullopt : resolveStored(workId);
        if (!resolved)
            continue;
        before.append(snapshot(workId, fields));
        // El idioma, antes que el título, como en `restore`.
        std::sort(fields.begin(), fields.end(), [](const QString &a, const QString &b) {
            return (a == idioma) > (b == idioma);
        });
        for (const QString &field : std::as_const(fields)) {
            writeField(workId, field, resolvedField(*resolved, field));
            setFieldCorrected(workId, field, false);
        }
        updateIncomplete(workId, resolved->incomplete());
        indexWork(workId);
    }
    if (!before.isEmpty()) {
        const int count = int(before.size());
        addHistory(ChangeType::Reset, count,
            count == 1 ? workTitle(toId(before[0][QStringLiteral("id")])) : QString(),
            count == 1 ? toId(before[0][QStringLiteral("id")]) : 0,
            { { QStringLiteral("obras"), before } });
    }
    transaction.commit();
    return int(before.size());
}

// --- Autores ----------------------------------------------------------------------------------

QList<AuthorInfo> Store::authors()
{
    QList<AuthorInfo> list;
    run(QStringLiteral("SELECT a.id, a.nombre, a.nombre_orden, n FROM (SELECT oa.autor AS autor, "
                       "count(DISTINCT oa.obra) AS n FROM obra_autor oa JOIN obra o ON o.id = oa.obra "
                       "WHERE o.visible = 1 GROUP BY oa.autor) JOIN autor a ON a.id = autor"),
        {}, [&](QSqlQuery &q) {
            list.append({ q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toString(),
                q.value(3).toLongLong() });
        });
    QHash<qint64, QString> keys;
    for (const AuthorInfo &a : std::as_const(list))
        keys.insert(a.id, fold(a.sort));
    std::sort(list.begin(), list.end(), [&](const AuthorInfo &a, const AuthorInfo &b) {
        const QString &ka = *keys.constFind(a.id);
        const QString &kb = *keys.constFind(b.id);
        return ka != kb ? ka < kb : a.id < b.id;
    });
    return list;
}

void Store::reindexAuthorWorks(qint64 authorId)
{
    QList<qint64> works;
    run(QStringLiteral("SELECT DISTINCT obra FROM obra_autor WHERE autor = ?"), { authorId },
        [&](QSqlQuery &q) { works << q.value(0).toLongLong(); });
    for (const qint64 work : std::as_const(works)) {
        updateAuthorSort(work);
        indexWork(work);
    }
}

void Store::mergeAuthors(qint64 into, const QList<qint64> &others)
{
    Transaction transaction(*this);
    if (!scalar(QStringLiteral("SELECT 1 FROM autor WHERE id = ?"), { into }).isValid())
        throw Error(QCoreApplication::translate("Store", "Ese autor ya no está en el catálogo."));
    QJsonArray merged;
    QSet<qint64> done { into };
    for (const qint64 other : others) {
        if (done.contains(other))
            continue;
        done << other;
        QJsonObject state;
        run(QStringLiteral("SELECT nombre FROM autor WHERE id = ?"), { other }, [&](QSqlQuery &q) {
            state = { { QStringLiteral("id"), other }, { QStringLiteral("nombre"), q.value(0).toString() } };
        });
        if (state.isEmpty())
            continue;
        QJsonArray aliases;
        run(QStringLiteral("SELECT clave FROM autor_alias WHERE autor = ?"), { other },
            [&](QSqlQuery &q) { aliases.append(q.value(0).toString()); });
        if (aliases.isEmpty())
            continue; // ya se había unido a otro
        QJsonArray links;
        run(QStringLiteral("SELECT a.obra, a.papel, a.orden, EXISTS (SELECT 1 FROM obra_autor b WHERE b.obra = a.obra "
                           "AND b.papel = a.papel AND b.autor = ?) FROM obra_autor a WHERE a.autor = ?"),
            { into, other }, [&](QSqlQuery &q) {
                links.append(QJsonArray { q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toInt(),
                    q.value(3).toBool() });
            });
        for (const QJsonValue &link : std::as_const(links)) {
            run(QStringLiteral("DELETE FROM obra_autor WHERE obra = ? AND papel = ? AND autor = ?"),
                { toId(link[0]), link[1].toString(), other });
            if (!link[3].toBool())
                run(QStringLiteral("INSERT INTO obra_autor (obra, papel, autor, orden) VALUES (?, ?, ?, ?)"),
                    { toId(link[0]), link[1].toString(), into, link[2].toInt() });
        }
        run(QStringLiteral("UPDATE autor_alias SET autor = ? WHERE autor = ?"), { into, other });
        // El autor se queda, sin libros ni alias, y así no se ve. Si se borrara, SQLite podría dar
        // su número a otro, y ya no habría forma de deshacer la unión.
        state.insert(QStringLiteral("alias"), aliases);
        state.insert(QStringLiteral("obras"), links);
        merged.prepend(state); // se deshacen al revés
    }
    if (!merged.isEmpty()) {
        reindexAuthorWorks(into);
        addHistory(ChangeType::MergeAuthors, int(merged.size()) + 1,
            scalar(QStringLiteral("SELECT nombre FROM autor WHERE id = ?"), { into }).toString(), 0,
            { { QStringLiteral("a"), into }, { QStringLiteral("otros"), merged } });
    }
    transaction.commit();
}

void Store::renameAuthor(qint64 id, const QString &name)
{
    const AuthorName parsed = parseAuthor(name);
    if (parsed.isEmpty())
        throw Error(QCoreApplication::translate("Store", "El nombre no puede quedar vacío."));
    Transaction transaction(*this);
    const QVariant owner = scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), { parsed.key });
    if (owner.isValid() && owner.toLongLong() != id)
        throw Error(QCoreApplication::translate(
            "Store", "Ya hay otro autor con ese nombre. Si son la misma persona, elige los dos y únelos."));
    QJsonObject before;
    run(QStringLiteral("SELECT nombre, nombre_orden FROM autor WHERE id = ?"), { id }, [&](QSqlQuery &q) {
        before = { { QStringLiteral("a"), id }, { QStringLiteral("nombre"), q.value(0).toString() },
            { QStringLiteral("orden"), q.value(1).toString() } };
    });
    if (before.isEmpty())
        throw Error(QCoreApplication::translate("Store", "Ese autor ya no está en el catálogo."));
    if (before[QStringLiteral("nombre")].toString() == parsed.display
        && before[QStringLiteral("orden")].toString() == parsed.sort)
        return;
    run(QStringLiteral("UPDATE autor SET nombre = ?, nombre_orden = ? WHERE id = ?"),
        { parsed.display, parsed.sort, id });
    // El nombre de antes sigue siendo un alias: un reescaneo lo reconoce.
    if (!owner.isValid()) {
        run(QStringLiteral("INSERT INTO autor_alias (clave, autor) VALUES (?, ?)"), { parsed.key, id });
        before.insert(QStringLiteral("alias"), parsed.key);
    }
    reindexAuthorWorks(id);
    addHistory(ChangeType::RenameAuthor, 1, parsed.display, 0, before);
    transaction.commit();
}

// --- Búsquedas guardadas ---------------------------------------------------------------------

QList<SavedSearch> Store::savedSearches()
{
    QList<SavedSearch> list;
    run(QStringLiteral("SELECT id, nombre, datos FROM busqueda_guardada ORDER BY nombre_clave"), {}, [&](QSqlQuery &q) {
        list.append({ q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toString() });
    });
    return list;
}

void Store::saveSearch(const QString &name, const QString &data)
{
    const QString clean = name.simplified();
    if (clean.isEmpty())
        throw Error(QCoreApplication::translate("Store", "El nombre no puede quedar vacío."));
    // Guardar con un nombre que ya existe es cambiarla.
    run(QStringLiteral("INSERT INTO busqueda_guardada (nombre, nombre_clave, datos) VALUES (?, ?, ?) "
                       "ON CONFLICT (nombre_clave) DO UPDATE SET nombre = excluded.nombre, datos = excluded.datos"),
        { clean, pathKey(clean), data });
}

void Store::deleteSearch(qint64 id)
{
    run(QStringLiteral("DELETE FROM busqueda_guardada WHERE id = ?"), { id });
}

} // namespace libros
