// Normalización de texto. Todo lo que se compara o se busca pasa por aquí, para que el
// catálogo se comporte igual en Windows y en Linux y con cualquier forma de Unicode.
#pragma once

#include <QString>
#include <QStringList>

namespace libros {

// Minúsculas, sin tildes ni signos, con las palabras separadas por un solo espacio:
// «García Márquez, Gabriel» → «garcia marquez gabriel» (B-2).
QString fold(const QString &text);

// Clave con la que se comparan las rutas y los nombres: NFC y sin distinguir mayúsculas
// (NF-13). A diferencia de `fold`, conserva tildes y signos.
QString pathKey(const QString &path);

// Expresión MATCH de FTS5 para lo que el usuario ha escrito: todas las palabras, cada una
// como principio de palabra. Vacía si no hay nada que buscar (B-1, B-2).
QString matchExpression(const QString &userText);

// Título para ordenar: sin el artículo inicial, si el idioma es uno de los conocidos.
QString titleSortKey(const QString &title, const QString &language);

// «Sombra del faro, La» → «La Sombra del faro».
QString moveTrailingArticle(const QString &title);

// Deshace las entidades HTML («&aacute;», «&#8212;», «&amp;»), una vez.
QString decodeEntities(const QString &text);

// Texto sin etiquetas HTML ni entidades, para las descripciones.
QString stripHtml(const QString &html);

} // namespace libros
