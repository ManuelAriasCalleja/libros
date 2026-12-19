#include "EditDialog.hpp"

#include "LanguageNames.hpp"
#include "VerticalScrollArea.hpp"
#include "libros/AuthorNames.hpp"
#include "libros/Values.hpp"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLocale>
#include <QScreen>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

namespace {

QString plainAuthors(const BookView &book)
{
    QStringList names;
    for (qsizetype i = 0; i < book.people.size(); ++i) {
        // Los traductores e ilustradores llevan su papel detrás del nombre, y no se tocan aquí.
        if (book.authors.value(i) == book.people[i].name)
            names << book.people[i].name;
    }
    return names.join(QStringLiteral("; "));
}

QStringList splitTags(const QString &text)
{
    QStringList tags;
    const QStringList pieces = text.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &piece : pieces) {
        if (!piece.trimmed().isEmpty())
            tags << piece.simplified();
    }
    return tags;
}

QString indexText(const BookView &book) { return book.seriesIndex ? plainNumber(*book.seriesIndex) : QString(); }

} // namespace

EditDialog::EditDialog(const QList<BookView> &books, const QStringList &languages, QWidget *parent)
    : QDialog(parent)
    , books_(books)
{
    setWindowTitle(isSingle() ? tr("Corregir los datos") : tr("Corregir %Ln libro(s)", nullptr, int(books.size())));

    // Con la letra grande, o en una pantalla baja, no cabe todo: se puede bajar, y los botones se ven siempre.
    auto *area = new VerticalScrollArea(this);
    auto *body = new QWidget(area);
    auto *intro = new QLabel(isSingle()
            ? tr("Los cambios se guardan en el programa. El fichero del libro no se toca.")
            : tr("Solo cambia lo que escribas. Lo que dejes como está se queda como lo tenga cada libro. Los ficheros "
                 "de los libros no se tocan."),
        this);
    intro->setWordWrap(true);

    form_ = new QFormLayout;
    form_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    if (isSingle())
        title_ = addLine(tr("&Título:"), common([](const BookView &b) { return b.title; }));
    authors_ = addLine(tr("A&utores:"), common(plainAuthors));
    authors_->setToolTip(tr("Si hay varios, sepáralos con punto y coma: Julio Ferrán; Eva Nadal"));
    series_ = addLine(tr("&Serie:"), common([](const BookView &b) { return b.series; }));
    index_ = addLine(tr("&Número en la serie:"), common(indexText));
    index_->setMaximumWidth(fontMetrics().averageCharWidth() * 14);

    language_ = new QComboBox(this);
    const Initial language = common([](const BookView &b) { return b.language; });
    initialLanguage_ = language.text;
    mixedLanguage_ = language.mixed;
    if (mixedLanguage_)
        language_->addItem(tr("(varios)"), QStringLiteral("?"));
    language_->addItem(tr("(no se sabe)"), QString());
    QStringList codes = languages;
    if (!initialLanguage_.isEmpty() && !codes.contains(initialLanguage_))
        codes.prepend(initialLanguage_);
    for (const char *code : { "es", "en", "ca", "gl", "eu", "fr", "de", "it", "pt", "la" }) {
        if (!codes.contains(QLatin1String(code)))
            codes << QLatin1String(code);
    }
    for (const QString &code : std::as_const(codes))
        language_->addItem(languageName(code), code);
    language_->setCurrentIndex(mixedLanguage_ ? 0 : language_->findData(initialLanguage_));
    form_->addRow(tr("&Idioma:"), language_);

    publisher_ = addLine(tr("&Editorial:"), common([](const BookView &b) { return b.publisher; }));
    date_ = addLine(tr("&Año o fecha:"), common([](const BookView &b) { return b.date; }));
    date_->setToolTip(tr("Un año, como 1985, o una fecha, como 1985-04-23"));
    if (isSingle()) {
        isbn_ = addLine(tr("IS&BN:"), common([](const BookView &b) { return b.isbn; }));
        tags_ = addLine(tr("Eti&quetas:"), common([](const BookView &b) { return b.tags.join(QStringLiteral(", ")); }));
        tags_->setToolTip(tr("Separadas por comas"));
        description_ = new QPlainTextEdit(books_.first().description, this);
        description_->setTabChangesFocus(true);
        initialDescription_ = description_->toPlainText();
        form_->addRow(tr("&Descripción:"), description_);
    } else {
        tags_ = addLine(tr("Añadir eti&quetas:"), {});
        removeTags_ = addLine(tr("&Quitar etiquetas:"), {});
        tags_->setToolTip(tr("Separadas por comas"));
        removeTags_->setToolTip(tr("Separadas por comas"));
    }

    problem_ = new QLabel(this);
    problem_->setWordWrap(true);
    problem_->hide();

    auto *buttons = new QDialogButtonBox(this);
    buttons->addButton(tr("Guardar"), QDialogButtonBox::AcceptRole);
    buttons->addButton(tr("Cancelar"), QDialogButtonBox::RejectRole);
    reset_ = buttons->addButton(tr("&Volver a los datos del fichero"), QDialogButtonBox::ResetRole);
    reset_->setVisible(std::any_of(
        books_.cbegin(), books_.cend(), [](const BookView &b) { return !b.corrected.isEmpty(); }));
    connect(buttons, &QDialogButtonBox::accepted, this, &EditDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(reset_, &QPushButton::clicked, this, [this] {
        emit resetRequested(workIds());
        QDialog::reject();
    });

    auto *layout = new QVBoxLayout(this);
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->addWidget(intro);
    bodyLayout->addLayout(form_, 1);
    area->setWidget(body);
    layout->addWidget(area, 1);
    layout->addWidget(problem_);
    layout->addWidget(buttons);
    (title_ ? title_ : authors_)->setFocus();

    const QSize available = screen()->availableGeometry().size() * 9 / 10;
    const int width = std::min(fontMetrics().averageCharWidth() * 80, available.width());
    setMinimumWidth(width);
    const int buttonsHeight = sizeHint().height() - area->sizeHint().height();
    resize(width, std::min(body->sizeHint().height() + buttonsHeight + fontMetrics().height(), available.height()));
}

EditDialog::Initial EditDialog::common(const std::function<QString(const BookView &)> &value) const
{
    Initial initial { value(books_.first()), false };
    for (const BookView &book : books_) {
        if (value(book) != initial.text)
            return { QString(), true };
    }
    return initial;
}

QLineEdit *EditDialog::addLine(const QString &label, const Initial &initial)
{
    auto *line = new QLineEdit(initial.text, this);
    if (initial.mixed)
        line->setPlaceholderText(tr("(varios)"));
    initial_.insert(line, initial);
    form_->addRow(label, line);
    return line;
}

QList<qint64> EditDialog::workIds() const
{
    QList<qint64> ids;
    for (const BookView &book : books_)
        ids << book.workId;
    return ids;
}

BookEdit EditDialog::edit() const
{
    BookEdit e;
    const auto changed = [this](const QLineEdit *line) { return line && line->text() != initial_.value(line).text; };
    if (changed(title_))
        e.title = title_->text();
    if (changed(authors_))
        e.authors = splitAuthors(authors_->text());
    if (changed(series_))
        e.series = series_->text();
    if (changed(index_)) {
        bool ok = false;
        const double value = QString(index_->text()).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
        e.seriesIndex = ok ? std::optional(value) : std::nullopt;
    }
    const QString language = language_->currentData().toString();
    if (language != (mixedLanguage_ ? QStringLiteral("?") : initialLanguage_))
        e.language = language;
    if (changed(publisher_))
        e.publisher = publisher_->text();
    if (changed(date_))
        e.date = date_->text();
    if (changed(isbn_))
        e.isbn = isbn_->text();
    if (isSingle()) {
        if (changed(tags_))
            e.tags = splitTags(tags_->text());
        if (description_->toPlainText() != initialDescription_)
            e.description = description_->toPlainText();
    } else {
        e.addTags = splitTags(tags_->text());
        e.removeTags = splitTags(removeTags_->text());
    }
    return e;
}

// Se comprueba aquí, con el diálogo abierto, para poder arreglarlo sin volver a empezar.
QString EditDialog::problem() const
{
    if (title_ && title_->text().trimmed().isEmpty())
        return tr("El título no puede quedar vacío.");
    if (isbn_ && !isbn_->text().trimmed().isEmpty() && isbn_->text() != initial_.value(isbn_).text
        && normalizeIsbn(isbn_->text()).isEmpty())
        return tr("Ese ISBN no es válido. Compruébalo, o deja la casilla vacía.");
    if (!date_->text().trimmed().isEmpty() && date_->text() != initial_.value(date_).text
        && normalizeDate(date_->text()).isEmpty())
        return tr("La fecha tiene que ser un año, como 1985, o una fecha completa, como 1985-04-23.");
    if (!index_->text().trimmed().isEmpty() && index_->text() != initial_.value(index_).text) {
        bool ok = false;
        QString(index_->text()).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
        if (!ok)
            return tr("El número en la serie tiene que ser un número.");
    }
    return {};
}

void EditDialog::accept()
{
    const QString text = problem();
    problem_->setText(text.isEmpty() ? QString() : QStringLiteral("⚠ ") + text);
    problem_->setVisible(!text.isEmpty());
    if (text.isEmpty())
        QDialog::accept();
}

} // namespace libros
