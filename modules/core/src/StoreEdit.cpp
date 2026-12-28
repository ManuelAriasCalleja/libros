// Las correcciones del usuario y su historial: la parte del almacén que las guarda y las deshace.

#include "SearchCache.hpp"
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

#include <algorithm>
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

constexpr std::array<TypeName, 12> typeNames { {
    { ChangeType::Edit, "corregir" },
    { ChangeType::Confirm, "confirmar" },
    { ChangeType::Reset, "restaurar" },
    { ChangeType::Group, "agrupar" },
    { ChangeType::Split, "separar" },
    { ChangeType::Reject, "distintos" },
    { ChangeType::MergeAuthors, "fusionar_autores" },
    { ChangeType::RenameAuthor, "renombrar_autor" },
    { ChangeType::SaveSearch, "guardar_busqueda" },
    { ChangeType::DeleteSearch, "olvidar_busqueda" },
    { ChangeType::Discard, "quitar_repetidos" },
    { ChangeType::DiscardFaulty, "quitar_con_problemas" },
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

// Las etiquetas se escriben deprisa: «mar» no corrige «Mar», pero «Novela histórica» sí corrige «novela
// historica».
bool isBetterSpelled(const QString &name, const QString &old)
{
    const auto marks = [](const QString &s) { return s.normalized(QString::NormalizationForm_D).size() - s.size(); };
    const QString lower = name.toLower();
    return marks(name) > marks(old) || (marks(name) == marks(old) && name != lower && name != old);
}

QJsonArray fromIds(const QList<qint64> &ids)
{
    QJsonArray array;
    for (const qint64 id : ids)
        array.append(id);
    return array;
}

QList<qint64> toIds(const QJsonValue &list)
{
    QList<qint64> ids;
    const QJsonArray array = list.toArray();
    for (const QJsonValue &id : array)
        ids << id.toInteger();
    return ids;
}

QList<QList<qint64>> toGroups(const QJsonValue &list)
{
    QList<QList<qint64>> groups;
    const QJsonArray array = list.toArray();
    for (const QJsonValue &group : array)
        groups << toIds(group);
    return groups;
}

// Un cambio, tal como se pidió. Lo que no se toca no está, que no es lo mismo que estar vacío.
QJsonObject toJson(const BookEdit &e)
{
    QJsonObject o;
    const std::pair<const char *, const std::optional<QString> &> texts[] { { "titulo", e.title }, { "serie", e.series },
        { "descripcion", e.description }, { "idioma", e.language }, { "editorial", e.publisher }, { "fecha", e.date }, { "isbn", e.isbn } };
    for (const auto &[key, value] : texts) {
        if (value)
            o.insert(QLatin1String(key), *value);
    }
    if (e.authors)
        o.insert(QStringLiteral("autores"), QJsonArray::fromStringList(*e.authors));
    if (e.seriesIndex)
        o.insert(QStringLiteral("posicion"), *e.seriesIndex ? QJsonValue(**e.seriesIndex) : QJsonValue());
    if (e.tags)
        o.insert(QStringLiteral("etiquetas"), QJsonArray::fromStringList(*e.tags));
    if (!e.addTags.isEmpty())
        o.insert(QStringLiteral("anadir"), QJsonArray::fromStringList(e.addTags));
    if (!e.removeTags.isEmpty())
        o.insert(QStringLiteral("quitar"), QJsonArray::fromStringList(e.removeTags));
    return o;
}

BookEdit editFrom(const QJsonObject &o)
{
    BookEdit e;
    const std::pair<const char *, std::optional<QString> &> texts[] { { "titulo", e.title }, { "serie", e.series },
        { "descripcion", e.description }, { "idioma", e.language }, { "editorial", e.publisher }, { "fecha", e.date }, { "isbn", e.isbn } };
    for (const auto &[key, value] : texts) {
        if (o.contains(QLatin1String(key)))
            value = o.value(QLatin1String(key)).toString();
    }
    const auto list = [&](const QString &key) { return o.value(key).toVariant().toStringList(); };
    if (o.contains(QStringLiteral("autores")))
        e.authors = list(QStringLiteral("autores"));
    if (const QJsonValue position = o.value(QStringLiteral("posicion")); !position.isUndefined())
        e.seriesIndex.emplace(position.isDouble() ? std::optional(position.toDouble()) : std::nullopt);
    if (o.contains(QStringLiteral("etiquetas")))
        e.tags = list(QStringLiteral("etiquetas"));
    e.addTags = list(QStringLiteral("anadir"));
    e.removeTags = list(QStringLiteral("quitar"));
    return e;
}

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

QJsonArray Store::signatures(const QList<qint64> &works)
{
    QJsonArray list;
    for (const qint64 work : works)
        list.append(QJsonArray { work, sourceSignature(work) });
    return list;
}

// Lo que el usuario no ha corregido, como lo digan ahora las fuentes.
void Store::refreshFromSources(qint64 workId, const QStringList &fields)
{
    const std::optional<ResolvedBook> resolved = resolveStored(workId);
    if (!resolved)
        return;
    for (const QString &name : fields) {
        if (!isFieldCorrected(workId, name))
            writeField(workId, name, resolvedField(*resolved, name));
    }
    updateIncomplete(workId,
        (resolved->missingTitle && !isFieldCorrected(workId, titulo))
            || (resolved->missingAuthor && !isFieldCorrected(workId, autores)));
    updateSorts(workId);
    indexWork(workId);
}

void Store::updateSorts(qint64 workId)
{
    run(QStringLiteral("UPDATE obra SET fecha_orden = coalesce((SELECT max(e.fecha) FROM edicion e "
                       "WHERE e.obra = obra.id), '') WHERE id = ?"),
        { workId });
    // El artículo que se salta depende del idioma, que es el de la edición que se enseña. Sin ninguna, se queda como esté.
    const qint64 edition = primaryEdition(workId);
    if (!edition)
        return;
    QString sort, before;
    run(QStringLiteral("SELECT o.titulo, o.titulo_orden, e.idioma FROM obra o JOIN edicion e ON e.id = ? WHERE o.id = ?"),
        { edition, workId }, [&](QSqlQuery &q) {
            sort = titleSortKey(q.value(0).toString(), q.value(2).toString());
            before = q.value(1).toString();
        });
    if (sort != before)
        run(QStringLiteral("UPDATE obra SET titulo_orden = ? WHERE id = ?"), { sort.isNull() ? QStringLiteral("") : sort, workId });
}

const QStringList &Store::workFields()
{
    static const QStringList fields { titulo, autores, serie, descripcion, etiquetas };
    return fields;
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
        if (field == fecha || field == idioma)
            updateSorts(workId);
    } else if (field == titulo && value.toString() != workTitle(workId)) {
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

void Store::addHistory(
    ChangeType type, int count, const QString &name, qint64 work, const QJsonObject &data, const QJsonObject &request)
{
    QJsonObject all = data;
    all.insert(QStringLiteral("n"), count);
    all.insert(QStringLiteral("t"), name);
    all.insert(QStringLiteral("w"), work);
    all.insert(QStringLiteral("r"), request);
    run(QStringLiteral("INSERT INTO historial (fecha, tipo, datos) VALUES (?, ?, ?)"),
        { now(), typeCode(type), QString::fromUtf8(QJsonDocument(all).toJson(QJsonDocument::Compact)) });
    run(QStringLiteral("DELETE FROM historial WHERE id <= (SELECT max(id) FROM historial) - %1").arg(maxHistory));
    // Hecha otra cosa, lo deshecho ya no se puede rehacer: se haría sobre algo distinto.
    if (redoing_)
        run(QStringLiteral("DELETE FROM deshecho WHERE id = ?"), { redoing_ });
    else
        run(QStringLiteral("DELETE FROM deshecho"));
}

void Store::clearHistory()
{
    run(QStringLiteral("DELETE FROM historial"));
    run(QStringLiteral("DELETE FROM deshecho"));
}

std::optional<Change> Store::topOf(const QString &table)
{
    std::optional<Change> change;
    run(QStringLiteral("SELECT id, tipo, json_extract(datos, '$.n'), json_extract(datos, '$.t'), "
                       "coalesce(json_extract(datos, '$.w'), 0), coalesce(json_extract(datos, '$.x'), 0) "
                       "FROM %1 ORDER BY id DESC LIMIT 1")
            .arg(table),
        {}, [&](QSqlQuery &q) {
            if (const auto type = typeFrom(q.value(1).toString()))
                change = Change { q.value(0).toLongLong(), *type, q.value(2).toInt(), q.value(3).toString(),
                    q.value(4).toLongLong(), q.value(5).toInt() };
        });
    return change;
}

std::optional<Change> Store::lastChange() { return topOf(QStringLiteral("historial")); }

std::optional<Change> Store::lastUndone() { return topOf(QStringLiteral("deshecho")); }

std::optional<Change> Store::redo(qint64 id, const QList<Discarded> &discarded)
{
    const std::optional<Change> undone = lastUndone();
    if (!undone || (id && undone->id != id))
        return std::nullopt;
    const QJsonObject data
        = QJsonDocument::fromJson(
            scalar(QStringLiteral("SELECT datos FROM deshecho WHERE id = ?"), { undone->id }).toString().toUtf8())
              .object();
    const QJsonObject request = data[QStringLiteral("r")].toObject();
    const QList<qint64> works = toIds(request[QStringLiteral("obras")]);

    const auto restoreFlags = qScopeGuard([this] {
        redoing_ = 0;
        redoWorks_.clear();
    });
    redoing_ = undone->id;
    redoWorks_ = toIds(data[QStringLiteral("n_obras")]);
    bool done = false;
    try {
        // Los libros que se crearon al separar tienen que volver a ser los mismos: lo que se rehaga después
        // los llama por su número, que entretanto puede haberle tocado a otro.
        for (const qint64 work : std::as_const(redoWorks_)) {
            if (scalar(QStringLiteral("SELECT 1 FROM obra WHERE id = ?"), { work }).isValid())
                throw Error(QCoreApplication::translate("Store", "Eso ya no se puede rehacer: desde entonces han cambiado los libros."));
        }
        switch (undone->type) {
        case ChangeType::Edit:
            done = editBooks(works, editFrom(request[QStringLiteral("cambio")].toObject())) > 0;
            break;
        case ChangeType::Confirm:
            done = confirmBooks(works) > 0;
            break;
        case ChangeType::Reset:
            done = resetBooks(works) > 0;
            break;
        case ChangeType::Group:
            done = groupWorks(toGroups(request[QStringLiteral("grupos")]), request[QStringLiteral("primero")].toBool()) > 0;
            break;
        case ChangeType::Split:
            done = splitWork(works.value(0)) > 0;
            break;
        case ChangeType::Reject:
            done = rejectGroups(toGroups(request[QStringLiteral("grupos")])) > 0;
            break;
        case ChangeType::MergeAuthors:
            done = mergeAuthors(toId(request[QStringLiteral("a")]), toIds(request[QStringLiteral("otros")]),
                request[QStringLiteral("nombre")].toString());
            break;
        case ChangeType::RenameAuthor:
            done = renameAuthor(toId(request[QStringLiteral("a")]), request[QStringLiteral("nombre")].toString());
            break;
        case ChangeType::SaveSearch:
            done = saveSearch(request[QStringLiteral("nombre")].toString(), request[QStringLiteral("datos")].toString());
            break;
        case ChangeType::DeleteSearch:
            done = deleteSearch(toId(request[QStringLiteral("id")]));
            break;
        case ChangeType::Discard:
        case ChangeType::DiscardFaulty:
            done = discardFiles(discarded) > 0;
            break;
        }
    } catch (const Error &e) {
        // Si esto no se puede, tampoco lo que se hizo después. Si es que otro está escribiendo, luego se podrá.
        if (e.kind() != Error::Kind::Busy)
            run(QStringLiteral("DELETE FROM deshecho"));
        throw;
    }
    if (done)
        return lastChange();
    run(QStringLiteral("DELETE FROM deshecho WHERE id = ?"), { undone->id });
    return std::nullopt;
}

std::optional<Change> Store::undo(qint64 id, const QSet<qint64> &restored)
{
    return undoDiscard(id, [&] { return restored; });
}

std::optional<Change> Store::undoDiscard(qint64 id, const std::function<QSet<qint64>()> &bringBack)
{
    Transaction transaction(*this);
    const std::optional<Change> change = lastChange();
    // Se deshace lo que el usuario ha visto: si mientras tanto la última es otra, no es eso lo que quería.
    if (!change || (id && change->id != id))
        return std::nullopt;
    const QSet<qint64> restored = bringBack();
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
    // Los libros de un autor que se han dado de alta, o cuyo fichero se ha vuelto a leer, desde que se
    // hizo lo que se deshace: sus autores son los que digan ahora las fuentes.
    const auto refreshAuthors = [&](const QList<qint64> &authors) {
        QHash<qint64, QString> known;
        const QJsonArray saved = data[QStringLiteral("f")].toArray();
        for (const QJsonValue &entry : saved)
            known.insert(toId(entry[0]), entry[1].toString());
        if (!data.contains(QStringLiteral("f")))
            return; // de una versión anterior, que no lo apuntaba
        QSet<qint64> works(known.keyBegin(), known.keyEnd());
        for (const qint64 author : authors)
            run(QStringLiteral("SELECT obra FROM obra_autor WHERE autor = ?"), { author },
                [&](QSqlQuery &q) { works << q.value(0).toLongLong(); });
        for (const qint64 work : std::as_const(works)) {
            if (isLive(work) && !(known.contains(work) && known.value(work) == sourceSignature(work)))
                refreshFromSources(work, { autores });
        }
    };
    const auto renameBack = [&](const QJsonObject &from) {
        const qint64 author = toId(from[QStringLiteral("a")]);
        run(QStringLiteral("UPDATE autor SET nombre = ?, nombre_orden = ? WHERE id = ?"),
            { from[QStringLiteral("nombre")].toString(), from[QStringLiteral("orden")].toString(), author });
        // El alias que se añadió se quita, o vuelve al autor del que era.
        if (from.contains(QStringLiteral("alias_de")))
            run(QStringLiteral("UPDATE autor_alias SET autor = ? WHERE clave = ? AND autor = ?"),
                { toId(from[QStringLiteral("alias_de")]), from[QStringLiteral("alias")].toString(), author });
        else if (from.contains(QStringLiteral("alias")))
            run(QStringLiteral("DELETE FROM autor_alias WHERE clave = ? AND autor = ?"),
                { from[QStringLiteral("alias")].toString(), author });
        reindexAuthorWorks(author);
    };

    switch (change->type) {
    case ChangeType::Edit:
    case ChangeType::Confirm:
    case ChangeType::Reset: {
        const QJsonArray works = data[QStringLiteral("obras")].toArray();
        for (const QJsonValue &work : works)
            restore(work.toObject());
        // Los nombres que se escribieron de otra forma, al revés de como se cambiaron.
        const QJsonArray names = data[QStringLiteral("nombres")].toArray();
        for (qsizetype i = names.size() - 1; i >= 0; --i)
            respellBack(names[i].toArray());
        break;
    }
    case ChangeType::Group:
    case ChangeType::Discard:
    case ChangeType::DiscardFaulty: {
        QJsonArray groups = data[QStringLiteral("grupos")].toArray();
        if (removesFiles(change->type)) {
            QSet<qint64> works;
            const QJsonArray files = data[QStringLiteral("b")].toArray();
            for (const QJsonValue &file : files) {
                if (!restored.contains(toId(file[0])))
                    continue;
                works << toId(file[4]);
                // Si su número es ahora de un fichero que está en otro sitio, ya lo verá el siguiente escaneo.
                if (!scalar(QStringLiteral("SELECT 1 FROM fichero WHERE id = ? AND estado = 'desaparecido' "
                                           "AND coleccion = ? AND ruta = ?"),
                        { toId(file[0]), toId(file[2]), file[3].toString() })
                         .isValid())
                    continue;
                run(QStringLiteral("UPDATE fichero SET estado = ?, reintentar = coalesce(?, reintentar), "
                                   "desaparecido_desde = NULL WHERE id = ?"),
                    { file[5].toString(QStringLiteral("presente")), variantOrNull(file[6]), toId(file[0]) });
                const QJsonArray issues = file[7].toArray();
                for (const QJsonValue &issue : issues)
                    run(QStringLiteral("INSERT INTO incidencia (coleccion, fichero, ruta, tipo, detalle, fecha) "
                                       "VALUES (?, ?, ?, ?, ?, ?)"),
                        { toId(file[2]), toId(file[0]), file[3].toString(), issue[0].toString(), issue[1].toString(),
                            issue[2].toString() });
            }
            // Un libro del que no ha vuelto nada se queda con el otro: separarlos sería perder de vista lo corregido.
            QSet<qint64> lost;
            for (const QJsonValue &file : files) {
                if (!works.contains(toId(file[4])))
                    lost << toId(file[4]);
            }
            QJsonArray back;
            for (const QJsonValue &group : std::as_const(groups)) {
                QJsonObject kept = group.toObject();
                const bool ownerLost = lost.contains(toId(group[QStringLiteral("o")]));
                QJsonArray moved;
                const QJsonArray editions = group[QStringLiteral("e")].toArray();
                for (const QJsonValue &edition : editions) {
                    const qint64 from = toId(edition[1]);
                    if (works.contains(from) || (!ownerLost && !lost.contains(from)))
                        moved.append(edition);
                }
                if (moved.isEmpty())
                    continue;
                kept[QStringLiteral("e")] = moved;
                if (ownerLost)
                    kept[QStringLiteral("p")] = QJsonValue(); // el suyo ya no está
                back.append(kept);
            }
            groups = back;
        }
        // Al revés de como se hicieron, por si un libro estaba en dos grupos.
        for (qsizetype i = groups.size() - 1; i >= 0; --i)
            moveBack(groups[i]);
        // Si un fichero se ha vuelto a leer mientras estaban juntos, lo suyo no está puesto al día.
        for (const QJsonValue &group : std::as_const(groups)) {
            const QJsonArray before = group[QStringLiteral("f")].toArray();
            for (const QJsonValue &entry : before) {
                if (isLive(toId(entry[0])) && sourceSignature(toId(entry[0])) != entry[1].toString())
                    refreshFromSources(toId(entry[0]), workFields());
            }
        }
        break;
    }
    case ChangeType::Split: {
        moveBack(data);
        const QJsonArray pairs = data[QStringLiteral("d")].toArray();
        for (const QJsonValue &pair : pairs)
            run(QStringLiteral("DELETE FROM distinto WHERE menor = ? AND mayor = ?"), { toId(pair[0]), toId(pair[1]) });
        if (data.contains(QStringLiteral("dg")))
            run(QStringLiteral("DELETE FROM distinto_grupo WHERE grupo = ?"), { toId(data[QStringLiteral("dg")]) });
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
        const QJsonArray groups = data[QStringLiteral("dg")].toArray();
        for (const QJsonValue &group : groups)
            run(QStringLiteral("DELETE FROM distinto_grupo WHERE grupo = ?"), { toId(group) });
        break;
    }
    case ChangeType::MergeAuthors: {
        const qint64 into = toId(data[QStringLiteral("a")]);
        if (data.contains(QStringLiteral("ren")))
            renameBack(data[QStringLiteral("ren")].toObject());
        QList<qint64> involved { into };
        const QJsonArray others = data[QStringLiteral("otros")].toArray();
        for (const QJsonValue &other : others) {
            const qint64 author = toId(other[QStringLiteral("id")]);
            const QJsonArray aliases = other[QStringLiteral("alias")].toArray();
            for (const QJsonValue &alias : aliases)
                run(QStringLiteral("UPDATE autor_alias SET autor = ? WHERE clave = ? AND autor = ?"),
                    { author, alias.toString(), into });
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
                } else if (link.toArray().size() > 4) {
                    run(QStringLiteral("UPDATE obra_autor SET orden = ? WHERE obra = ? AND papel = ? AND autor = ?"),
                        { link[4].toInt(), work, role, into });
                }
                run(QStringLiteral("INSERT OR IGNORE INTO obra_autor (obra, papel, autor, orden) VALUES (?, ?, ?, ?)"),
                    { work, role, author, link[2].toInt() });
            }
            reindexAuthorWorks(author);
            involved << author;
        }
        reindexAuthorWorks(into);
        refreshAuthors(involved);
        break;
    }
    case ChangeType::RenameAuthor:
        renameBack(data);
        refreshAuthors({ toId(data[QStringLiteral("a")]) });
        break;
    case ChangeType::SaveSearch:
    case ChangeType::DeleteSearch: {
        const qint64 search = toId(data[QStringLiteral("id")]);
        run(QStringLiteral("DELETE FROM busqueda_guardada WHERE id = ?"), { search });
        if (data.contains(QStringLiteral("nombre")))
            run(QStringLiteral("INSERT INTO busqueda_guardada (id, nombre, nombre_clave, datos) VALUES (?, ?, ?, ?)"),
                { search, data[QStringLiteral("nombre")].toString(), pathKey(data[QStringLiteral("nombre")].toString()),
                    data[QStringLiteral("datos")].toString() });
        break;
    }
    }

    for (const qint64 work : std::as_const(touched)) {
        updateSorts(work);
        indexWork(work);
    }
    run(QStringLiteral("DELETE FROM historial WHERE id = ?"), { change->id });
    // Si no ha vuelto ningún fichero, no hay nada que volver a quitar.
    const bool nothingBack = removesFiles(change->type) && restored.isEmpty();
    if (data.contains(QStringLiteral("r")) && !nothingBack) {
        QJsonObject undone;
        for (const QString &key : { QStringLiteral("n"), QStringLiteral("t"), QStringLiteral("w"), QStringLiteral("r"),
                 QStringLiteral("x"), QStringLiteral("n_obras") }) {
            if (data.contains(key))
                undone.insert(key, data[key]);
        }
        run(QStringLiteral("INSERT INTO deshecho (fecha, tipo, datos) VALUES (?, ?, ?)"),
            { now(), typeCode(change->type), QString::fromUtf8(QJsonDocument(undone).toJson(QJsonDocument::Compact)) });
    } else {
        // O se hizo con una versión que no apuntaba qué se pidió: ni esto, ni lo que se hizo después.
        run(QStringLiteral("DELETE FROM deshecho"));
    }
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
    QJsonArray names; // los que se han escrito de otra forma
    QSet<qint64> done;
    for (const qint64 workId : workIds) {
        // Dos veces el mismo serían dos estados que deshacer, y el segundo está a medias.
        if (done.contains(workId) || !isLive(workId))
            continue;
        done << workId;
        QList<std::pair<QString, QJsonValue>> changes;
        // «julio ferran» y «Julio Ferrán» son el mismo autor, la misma serie o la misma etiqueta: si el
        // libro ya la tenía, lo que se corrige es cómo se escribe.
        QStringList respelled;
        // La que no tiene ningún libro quedó de algo deshecho: se escribe como se dice ahora.
        const auto reuse = [&](const char *table, const char *used, qint64 id, const QString &name, const QString &sort) {
            if (scalar(QString::fromLatin1(used), { id }).isValid()
                || !isBetterSpelled(name, scalar(QStringLiteral("SELECT nombre FROM %1 WHERE id = ?").arg(QLatin1String(table)), { id }).toString()))
                return;
            const QJsonArray old = respellName(QString::fromLatin1(table), id, name, sort);
            if (!old.isEmpty())
                names.append(old);
        };
        const auto respell = [&](const QString &field, const char *table, qint64 id, const QString &name, const QString &sort) {
            const QJsonArray old = respellName(QString::fromLatin1(table), id, name, sort);
            if (old.isEmpty())
                return;
            names.append(old);
            if (!respelled.contains(field))
                respelled << field;
        };
        const auto change = [&](const QString &field, const QJsonValue &value) {
            if (readField(workId, field) != value)
                changes.append({ field, value });
        };
        // El idioma, antes que el título: de él depende el artículo que se salta al ordenar.
        if (clean.language)
            change(idioma, clean.language->trimmed());
        if (clean.title)
            change(titulo, *clean.title);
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
            QSet<qint64> had;
            {
                const QJsonArray current = readField(workId, autores).toArray();
                for (const QJsonValue &row : current)
                    had << toId(row[0]);
            }
            for (const QString &name : *clean.authors) {
                const AuthorName author = parseAuthor(name);
                if (author.isEmpty())
                    continue;
                const qint64 id = authorId(author);
                if (!seen.contains(id))
                    rows.append(QJsonArray { id, QStringLiteral("autor"), order++ });
                seen << id;
                // Solo si es el mismo nombre: con un alias, es otra forma de llamarlo.
                if (parseAuthor(scalar(QStringLiteral("SELECT nombre FROM autor WHERE id = ?"), { id }).toString()).key != author.key)
                    continue;
                if (had.contains(id))
                    respell(autores, "autor", id, author.display, author.sort);
                else
                    reuse("autor", "SELECT 1 FROM obra_autor WHERE autor = ? LIMIT 1", id, author.display, author.sort);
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
                const QJsonValue old = value[QStringLiteral("s")];
                value[QStringLiteral("s")] = name.isEmpty() ? QJsonValue() : QJsonValue(seriesId(name));
                if (!name.isEmpty() && value[QStringLiteral("s")] == old)
                    respell(serie, "serie", toId(old), name, {});
                else if (!name.isEmpty())
                    reuse("serie", "SELECT 1 FROM obra WHERE serie = ? LIMIT 1", toId(value[QStringLiteral("s")]), name, {});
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
                // Al añadir a varios, no: ahí no se ve cómo estaba escrita.
                if (clean.tags && origin.contains(id)
                    && isBetterSpelled(tag, scalar(QStringLiteral("SELECT nombre FROM etiqueta WHERE id = ?"), { id }).toString()))
                    respell(etiquetas, "etiqueta", id, tag, {});
                else if (!origin.contains(id))
                    reuse("etiqueta", "SELECT 1 FROM obra_etiqueta WHERE etiqueta = ? LIMIT 1", id, tag, {});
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
        for (const QString &field : std::as_const(respelled)) {
            if (std::none_of(changes.cbegin(), changes.cend(), [&](const auto &c) { return c.first == field; }))
                changes.append({ field, readField(workId, field) });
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
            { { QStringLiteral("obras"), before }, { QStringLiteral("nombres"), names } },
            { { QStringLiteral("obras"), fromIds(workIds) }, { QStringLiteral("cambio"), toJson(edit) } });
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
            { { QStringLiteral("obras"), before } }, { { QStringLiteral("obras"), fromIds(workIds) } });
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
            { { QStringLiteral("obras"), before } }, { { QStringLiteral("obras"), fromIds(workIds) } });
    }
    transaction.commit();
    return int(before.size());
}

// --- Autores ----------------------------------------------------------------------------------

QList<AuthorInfo> Store::authors()
{
    const Snapshot snapshot(*this);
    const std::shared_ptr<const WorkSet> hidden = hiddenWorks();
    // Del índice salen ya juntas las obras de cada autor, y las repetidas (autor y también ilustrador),
    // seguidas.
    QHash<qint64, qint64> books;
    std::pair<qint64, qint64> last;
    run(QStringLiteral("SELECT autor, obra FROM obra_autor ORDER BY autor, obra"), {}, [&](QSqlQuery &q) {
        const std::pair<qint64, qint64> one { q.value(0).toLongLong(), q.value(1).toLongLong() };
        if (one != last && !hidden->contains(one.second))
            ++books[one.first];
        last = one;
    });
    std::vector<std::pair<QString, AuthorInfo>> found;
    found.reserve(size_t(books.size()));
    run(QStringLiteral("SELECT id, nombre, nombre_orden FROM autor"), {}, [&](QSqlQuery &q) {
        const qint64 id = q.value(0).toLongLong();
        if (const qint64 count = books.value(id)) {
            const QString sort = q.value(2).toString();
            found.push_back({ fold(sort), { id, q.value(1).toString(), sort, count } });
        }
    });
    std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) {
        return a.first != b.first ? a.first < b.first : a.second.id < b.second.id;
    });
    QList<AuthorInfo> list;
    list.reserve(qsizetype(found.size()));
    for (auto &[key, author] : found)
        list.append(std::move(author));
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

// Cambia cómo se escribe un nombre. Devuelve lo que hace falta para volver atrás; nada si ya estaba así.
QJsonArray Store::respellName(const QString &table, qint64 id, const QString &name, const QString &sort)
{
    const QString old = scalar(QStringLiteral("SELECT nombre FROM %1 WHERE id = ?").arg(table), { id }).toString();
    if (old == name)
        return {};
    QJsonArray before { table, id, old };
    if (table == QLatin1String("autor")) {
        before.append(scalar(QStringLiteral("SELECT nombre_orden FROM autor WHERE id = ?"), { id }).toString());
        run(QStringLiteral("UPDATE autor SET nombre = ?, nombre_orden = ? WHERE id = ?"), { name, sort, id });
        reindexAuthorWorks(id);
    } else {
        run(QStringLiteral("UPDATE %1 SET nombre = ? WHERE id = ?").arg(table), { name, id });
    }
    return before;
}

void Store::respellBack(const QJsonArray &before)
{
    const QString table = before[0].toString();
    if (table == QLatin1String("autor")) {
        run(QStringLiteral("UPDATE autor SET nombre = ?, nombre_orden = ? WHERE id = ?"),
            { before[2].toString(), before[3].toString(), toId(before[1]) });
        reindexAuthorWorks(toId(before[1]));
    } else if (table == QLatin1String("serie") || table == QLatin1String("etiqueta")) {
        run(QStringLiteral("UPDATE %1 SET nombre = ? WHERE id = ?").arg(table), { before[2].toString(), toId(before[1]) });
    }
}

// Los libros de unos autores, y lo que dicen ahora sus fuentes: ver `refreshAuthors` en `undo`.
QJsonArray Store::authorSignatures(const QList<qint64> &authors)
{
    QSet<qint64> works;
    for (const qint64 author : authors)
        run(QStringLiteral("SELECT obra FROM obra_autor WHERE autor = ?"), { author },
            [&](QSqlQuery &q) { works << q.value(0).toLongLong(); });
    return signatures(QList<qint64>(works.cbegin(), works.cend()));
}

bool Store::mergeAuthors(qint64 into, const QList<qint64> &others, const QString &newName)
{
    Transaction transaction(*this);
    if (!scalar(QStringLiteral("SELECT 1 FROM autor WHERE id = ?"), { into }).isValid())
        throw Error(QCoreApplication::translate("Store", "Ese autor ya no está en el catálogo."));
    const QJsonArray sources = authorSignatures(QList<qint64> { into } + others);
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
        run(QStringLiteral("SELECT a.obra, a.papel, a.orden, b.orden FROM obra_autor a LEFT JOIN obra_autor b "
                           "ON b.obra = a.obra AND b.papel = a.papel AND b.autor = ? WHERE a.autor = ?"),
            { into, other }, [&](QSqlQuery &q) {
                QJsonArray link { q.value(0).toLongLong(), q.value(1).toString(), q.value(2).toInt(), !q.value(3).isNull() };
                if (!q.value(3).isNull())
                    link.append(q.value(3).toInt());
                links.append(link);
            });
        for (const QJsonValue &link : std::as_const(links)) {
            run(QStringLiteral("DELETE FROM obra_autor WHERE obra = ? AND papel = ? AND autor = ?"),
                { toId(link[0]), link[1].toString(), other });
            if (!link[3].toBool())
                run(QStringLiteral("INSERT INTO obra_autor (obra, papel, autor, orden) VALUES (?, ?, ?, ?)"),
                    { toId(link[0]), link[1].toString(), into, link[2].toInt() });
            else // si firmaban los dos, queda en el sitio del primero
                run(QStringLiteral("UPDATE obra_autor SET orden = min(orden, ?) WHERE obra = ? AND papel = ? AND autor = ?"),
                    { link[2].toInt(), toId(link[0]), link[1].toString(), into });
        }
        run(QStringLiteral("UPDATE autor_alias SET autor = ? WHERE autor = ?"), { into, other });
        // El autor se queda, sin libros ni alias, y así no se ve. Si se borrara, SQLite podría dar
        // su número a otro, y ya no habría forma de deshacer la unión.
        state.insert(QStringLiteral("alias"), aliases);
        state.insert(QStringLiteral("obras"), links);
        merged.prepend(state); // se deshacen al revés
    }
    const QJsonObject renamed = newName.isEmpty() ? QJsonObject() : changeAuthorName(into, newName);
    if (merged.isEmpty() && renamed.isEmpty())
        return false;
    reindexAuthorWorks(into);
    const QString name = scalar(QStringLiteral("SELECT nombre FROM autor WHERE id = ?"), { into }).toString();
    if (merged.isEmpty()) {
        QJsonObject data = renamed;
        data.insert(QStringLiteral("f"), sources);
        addHistory(ChangeType::RenameAuthor, 1, name, 0, data,
            { { QStringLiteral("a"), into }, { QStringLiteral("nombre"), newName } });
    } else {
        QJsonObject data { { QStringLiteral("a"), into }, { QStringLiteral("otros"), merged }, { QStringLiteral("f"), sources } };
        if (!renamed.isEmpty())
            data.insert(QStringLiteral("ren"), renamed);
        addHistory(ChangeType::MergeAuthors, int(merged.size()) + 1, name, 0, data,
            { { QStringLiteral("a"), into }, { QStringLiteral("otros"), fromIds(others) }, { QStringLiteral("nombre"), newName } });
    }
    transaction.commit();
    return true;
}

// Devuelve lo que hace falta para volver atrás; nada si ya se llamaba así.
QJsonObject Store::changeAuthorName(qint64 id, const QString &name)
{
    const AuthorName parsed = parseAuthor(name);
    if (parsed.isEmpty())
        throw Error(QCoreApplication::translate("Store", "El nombre no puede quedar vacío."));
    const QVariant owner = scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), { parsed.key });
    const bool foreign = owner.isValid() && owner.toLongLong() != id;
    // De uno que no tiene ningún libro no se puede decir que es otro: ni sale en la lista.
    if (foreign && scalar(QStringLiteral("SELECT 1 FROM obra_autor WHERE autor = ? LIMIT 1"), { owner }).isValid())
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
        return {};
    run(QStringLiteral("UPDATE autor SET nombre = ?, nombre_orden = ? WHERE id = ?"),
        { parsed.display, parsed.sort, id });
    // El nombre de antes sigue siendo un alias: un reescaneo lo reconoce.
    if (foreign) {
        run(QStringLiteral("UPDATE autor_alias SET autor = ? WHERE clave = ?"), { id, parsed.key });
        before.insert(QStringLiteral("alias"), parsed.key);
        before.insert(QStringLiteral("alias_de"), owner.toLongLong());
    } else if (!owner.isValid()) {
        run(QStringLiteral("INSERT INTO autor_alias (clave, autor) VALUES (?, ?)"), { parsed.key, id });
        before.insert(QStringLiteral("alias"), parsed.key);
    }
    return before;
}

bool Store::renameAuthor(qint64 id, const QString &name)
{
    Transaction transaction(*this);
    const QJsonArray sources = authorSignatures({ id });
    QJsonObject before = changeAuthorName(id, name);
    if (before.isEmpty())
        return false;
    before.insert(QStringLiteral("f"), sources);
    reindexAuthorWorks(id);
    addHistory(ChangeType::RenameAuthor, 1, scalar(QStringLiteral("SELECT nombre FROM autor WHERE id = ?"), { id }).toString(), 0,
        before, { { QStringLiteral("a"), id }, { QStringLiteral("nombre"), name } });
    transaction.commit();
    return true;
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

NamedRef Store::currentAuthor(const NamedRef &author)
{
    const QVariant alias
        = scalar(QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), { parseAuthor(author.name).key });
    const qint64 id = alias.isValid() ? alias.toLongLong() : author.id;
    const QVariant name = scalar(QStringLiteral("SELECT nombre FROM autor WHERE id = ?"), { id });
    return name.isValid() ? NamedRef { id, name.toString() } : author;
}

bool Store::saveSearch(const QString &name, const QString &data)
{
    const QString clean = name.simplified();
    if (clean.isEmpty())
        throw Error(QCoreApplication::translate("Store", "El nombre no puede quedar vacío."));
    Transaction transaction(*this);
    // Guardar con un nombre que ya existe es cambiarla.
    QJsonObject before;
    run(QStringLiteral("SELECT id, nombre, datos FROM busqueda_guardada WHERE nombre_clave = ?"), { pathKey(clean) },
        [&](QSqlQuery &q) {
            before = { { QStringLiteral("id"), q.value(0).toLongLong() }, { QStringLiteral("nombre"), q.value(1).toString() },
                { QStringLiteral("datos"), q.value(2).toString() } };
        });
    if (!before.isEmpty() && before.value(QStringLiteral("nombre")).toString() == clean
        && before.value(QStringLiteral("datos")).toString() == data)
        return false;
    if (before.isEmpty()) {
        const qint64 id = run(QStringLiteral("INSERT INTO busqueda_guardada (nombre, nombre_clave, datos) VALUES (?, ?, ?)"),
            { clean, pathKey(clean), data });
        before.insert(QStringLiteral("id"), id);
    } else {
        run(QStringLiteral("UPDATE busqueda_guardada SET nombre = ?, datos = ? WHERE id = ?"),
            { clean, data, toId(before.value(QStringLiteral("id"))) });
    }
    addHistory(ChangeType::SaveSearch, 1, clean, 0, before, { { QStringLiteral("nombre"), name }, { QStringLiteral("datos"), data } });
    transaction.commit();
    return true;
}

QJsonObject Store::resolveSearch(const QJsonObject &data, QString &missing)
{
    QJsonObject out = data;
    // ¿Sigue siendo el de ese número? Si no, el que se llame así.
    const auto resolve = [&](qint64 id, const QString &name, const QString &check, const QString &byKey, const QString &key) {
        if (name.isEmpty()) // guardada antes de que se apuntara
            return id;
        if (scalar(check, { id, key }).isValid())
            return id;
        const QVariant other = scalar(byKey, { key });
        if (!other.isValid() && missing.isEmpty())
            missing = name;
        return other.toLongLong();
    };
    const auto folded = [](const QString &name) { return fold(name).isEmpty() ? pathKey(name) : fold(name); };
    if (data.contains(QStringLiteral("coleccion"))) {
        const QString name = data.value(QStringLiteral("coleccion_nombre")).toString();
        out[QStringLiteral("coleccion")] = resolve(data.value(QStringLiteral("coleccion")).toInteger(), name,
            QStringLiteral("SELECT 1 FROM coleccion WHERE id = ? AND nombre_clave = ?"),
            QStringLiteral("SELECT id FROM coleccion WHERE nombre_clave = ?"), pathKey(name));
    }
    if (data.contains(QStringLiteral("etiqueta"))) {
        const QString name = data.value(QStringLiteral("etiqueta_nombre")).toString();
        out[QStringLiteral("etiqueta")] = resolve(data.value(QStringLiteral("etiqueta")).toInteger(), name,
            QStringLiteral("SELECT 1 FROM etiqueta WHERE id = ? AND clave = ?"),
            QStringLiteral("SELECT id FROM etiqueta WHERE clave = ?"), folded(name));
    }
    const auto named = [&](const QString &field, const QString &check, const QString &byKey, auto &&keyOf) {
        if (!data.contains(field))
            return;
        QJsonObject o = data.value(field).toObject();
        const QString name = o.value(QStringLiteral("nombre")).toString();
        o[QStringLiteral("id")] = resolve(o.value(QStringLiteral("id")).toInteger(), name, check, byKey, keyOf(name));
        out[field] = o;
    };
    // Por sus alias: si se le ha cambiado el nombre, o unido a otro, se le sigue encontrando.
    named(QStringLiteral("autor"), QStringLiteral("SELECT 1 FROM autor_alias WHERE autor = ? AND clave = ?"),
        QStringLiteral("SELECT autor FROM autor_alias WHERE clave = ?"), [](const QString &name) { return parseAuthor(name).key; });
    named(QStringLiteral("serie"), QStringLiteral("SELECT 1 FROM serie WHERE id = ? AND clave = ?"),
        QStringLiteral("SELECT id FROM serie WHERE clave = ?"), folded);
    return out;
}

bool Store::deleteSearch(qint64 id)
{
    Transaction transaction(*this);
    QJsonObject before;
    run(QStringLiteral("SELECT nombre, datos FROM busqueda_guardada WHERE id = ?"), { id }, [&](QSqlQuery &q) {
        before = { { QStringLiteral("id"), id }, { QStringLiteral("nombre"), q.value(0).toString() },
            { QStringLiteral("datos"), q.value(1).toString() } };
    });
    if (before.isEmpty())
        return false;
    run(QStringLiteral("DELETE FROM busqueda_guardada WHERE id = ?"), { id });
    addHistory(ChangeType::DeleteSearch, 1, before.value(QStringLiteral("nombre")).toString(), 0, before,
        { { QStringLiteral("id"), id } });
    transaction.commit();
    return true;
}

} // namespace libros
