#include "BookPanel.hpp"

#include "libros/Values.hpp"

#include "CoverPainter.hpp"
#include "LanguageNames.hpp"
#include "PlainText.hpp"

#include <QLocale>
#include <QPainter>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace libros {

class CoverWidget : public QWidget {
public:
    using QWidget::QWidget;

    void set(const QString &title, const QString &author)
    {
        title_ = title;
        author_ = author;
        pixmap_ = {};
        pending_ = true;
        update();
    }

    void setPixmap(const QPixmap &pixmap)
    {
        pixmap_ = pixmap;
        pending_ = false;
        update();
    }

    QSize sizeHint() const override { return { fontMetrics().height() * 10, fontMetrics().height() * 15 }; }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        const QSize size = QSize(200, 300).scaled(this->size(), Qt::KeepAspectRatio);
        const QRect box(QPoint((width() - size.width()) / 2, 0), size);
        if (!pixmap_.isNull())
            paintCover(painter, box, pixmap_);
        else
            paintPlaceholder(painter, box, title_, author_, pending_);
    }

private:
    QString title_;
    QString author_;
    QPixmap pixmap_;
    bool pending_ = false;
};

namespace {

QLabel *makeText(QWidget *parent)
{
    auto *label = new QLabel(parent);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    return label;
}

QString escaped(const QString &text) { return breakable(text).toHtmlEscaped(); }

// Ponerle a una etiqueta el texto que ya tiene también cuesta, si es largo.
void setText(QLabel *label, const QString &text)
{
    if (label->text() != text)
        label->setText(text);
}

// Más no se va a leer aquí, y colocarlo detendría la ventana.
constexpr qsizetype longestDescription = 10'000;

// Los datos vienen de los libros: se escapan, para que nada de lo que traigan se interprete.
QString link(const QString &kind, qint64 id, const QString &text)
{
    return QStringLiteral("<a href=\"%1:%2\">%3</a>").arg(kind, QString::number(id), escaped(text));
}

QString sizeText(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat); }

// El más cómodo de leer, si hay varios.
int preference(const QString &format)
{
    static const QStringList order { QStringLiteral("epub"), QStringLiteral("azw3"), QStringLiteral("mobi"),
        QStringLiteral("fb2"), QStringLiteral("pdf"), QStringLiteral("cbz"), QStringLiteral("cbr") };
    const qsizetype at = order.indexOf(format);
    return at < 0 ? int(order.size()) : int(at);
}

} // namespace

BookPanel::BookPanel(covers::CoverLoader &covers, QWidget *parent)
    : VerticalScrollArea(parent)
    , covers_(covers)
{
    auto *root = new QWidget(this);
    hint_ = new QLabel(root);
    hint_->setAlignment(Qt::AlignCenter);
    hint_->setWordWrap(true);
    hint_->setEnabled(false);
    content_ = new QWidget(root);
    cover_ = new CoverWidget(content_);
    cover_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    title_ = makeText(content_);
    title_->setTextFormat(Qt::PlainText);
    title_->setAlignment(Qt::AlignHCenter);
    authors_ = makeText(content_);
    authors_->setTextFormat(Qt::RichText);
    authors_->setAlignment(Qt::AlignHCenter);
    open_ = new QPushButton(content_);
    open_->setDefault(true);
    folder_ = new QPushButton(content_);
    copy_ = new QPushButton(content_);
    edit_ = new QPushButton(content_);
    fileLabel_ = new QLabel(content_);
    files_ = new QComboBox(content_);
    files_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    files_->setMinimumContentsLength(10);
    fileLabel_->setBuddy(files_);
    details_ = makeText(content_);
    details_->setTextFormat(Qt::RichText);
    description_ = makeText(content_);
    description_->setTextFormat(Qt::PlainText);

    auto *layout = new QVBoxLayout(content_);
    layout->addWidget(cover_);
    layout->addWidget(title_);
    layout->addWidget(authors_);
    layout->addWidget(open_);
    layout->addWidget(folder_);
    layout->addWidget(copy_);
    layout->addWidget(edit_);
    layout->addWidget(fileLabel_);
    layout->addWidget(files_);
    layout->addWidget(details_);
    layout->addWidget(description_);
    layout->addStretch(1);

    selection_ = new QWidget(root);
    selectionText_ = new QLabel(selection_);
    selectionText_->setAlignment(Qt::AlignCenter);
    selectionText_->setWordWrap(true);
    selectionCopy_ = new QPushButton(selection_);
    selectionEdit_ = new QPushButton(selection_);
    selectionGroup_ = new QPushButton(selection_);
    auto *selectionLayout = new QVBoxLayout(selection_);
    selectionLayout->addStretch(1);
    selectionLayout->addWidget(selectionText_);
    selectionLayout->addWidget(selectionCopy_);
    selectionLayout->addWidget(selectionEdit_);
    selectionLayout->addWidget(selectionGroup_);
    selectionLayout->addStretch(1);

    auto *outer = new QVBoxLayout(root);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(hint_, 1);
    outer->addWidget(content_, 1);
    outer->addWidget(selection_, 1);
    setWidget(root);

    connect(open_, &QPushButton::clicked, this, [this] { emit openRequested(selectedFile(), OpenMode::Read); });
    connect(folder_, &QPushButton::clicked, this, [this] { emit openRequested(selectedFile(), OpenMode::ShowInFolder); });
    connect(copy_, &QPushButton::clicked, this, &BookPanel::copyRequested);
    connect(selectionCopy_, &QPushButton::clicked, this, &BookPanel::copyRequested);
    connect(edit_, &QPushButton::clicked, this, &BookPanel::editRequested);
    connect(selectionEdit_, &QPushButton::clicked, this, &BookPanel::editRequested);
    connect(selectionGroup_, &QPushButton::clicked, this, &BookPanel::groupRequested);
    for (QLabel *label : { authors_, details_ })
        connect(label, &QLabel::linkActivated, this, &BookPanel::onLink);
    connect(&covers_, &covers::CoverLoader::ready, this, [this](qint64 id, const QImage &image) {
        if (book_ && book_->workId == id)
            cover_->setPixmap(QPixmap::fromImage(image));
    });
    retranslate();
    clear();
}

void BookPanel::retranslate()
{
    hint_->setText(tr("Elige un libro de la lista para ver sus datos."));
    open_->setText(tr("A&brir"));
    folder_->setText(tr("&Mostrar en carpeta"));
    copy_->setText(tr("Co&piar al eReader…"));
    selectionCopy_->setText(tr("Co&piar al eReader…"));
    edit_->setText(tr("Corregir los &datos…"));
    selectionEdit_->setText(tr("Corregir los &datos…"));
    selectionGroup_->setText(tr("A&grupar: son el mismo libro"));
    if (selectionCount_ > 1)
        showSelection(selectionCount_);
    if (book_)
        showBook(*book_);
}

void BookPanel::clear()
{
    book_.reset();
    selectionCount_ = 0;
    selection_->hide();
    content_->hide();
    hint_->show();
}

void BookPanel::setWaiting()
{
    content_->setEnabled(false);
    selection_->setEnabled(false);
}

void BookPanel::showSelection(int count)
{
    selection_->setEnabled(true);
    book_.reset();
    selectionCount_ = count;
    selectionText_->setText(tr("%Ln libro(s) elegido(s)", nullptr, count));
    hint_->hide();
    content_->hide();
    selection_->show();
}

qint64 BookPanel::selectedFile() const
{
    if (!book_ || book_->files.isEmpty())
        return 0;
    return files_->currentData().toLongLong();
}

void BookPanel::showBook(const BookView &book)
{
    const bool sameBook = book_ && book_->workId == book.workId;
    const qint64 fileBefore = sameBook ? selectedFile() : 0;
    book_ = book;
    content_->setEnabled(true);

    QFont font = this->font();
    font.setPointSizeF(font.pointSizeF() * 1.3);
    font.setBold(true);
    title_->setFont(font);
    setText(title_, breakable(book.title));

    QStringList people;
    for (qsizetype i = 0; i < book.people.size(); ++i)
        people << link(QStringLiteral("autor"), book.people[i].id, book.authors.value(i));
    setText(authors_, people.join(QStringLiteral(", ")));
    authors_->setVisible(!people.isEmpty());

    // Solo lo que se puede abrir; lo desaparecido, si no hay otra cosa.
    files_->clear();
    int best = -1;
    int previous = -1;
    QString bestFormat;
    for (const FileView &file : book.files) {
        if (file.state == QLatin1String("desaparecido"))
            continue;
        const QString folder = QString(file.collection + QLatin1Char('/') + file.path).section(QLatin1Char('/'), 0, -2);
        files_->addItem(QStringLiteral("%1 · %2 · %3").arg(formatName(file.format), sizeText(file.size), folder), file.id);
        const int last = files_->count() - 1;
        if (best < 0 || preference(file.format) < preference(bestFormat)) {
            best = last;
            bestFormat = file.format;
        }
        if (file.id == fileBefore)
            previous = last; // el que se había elegido a mano
    }
    files_->setCurrentIndex(previous >= 0 ? previous : best);
    fileLabel_->setText(tr("Está en %Ln fichero(s):", nullptr, files_->count()));
    fileLabel_->setVisible(files_->count() > 1);
    files_->setVisible(files_->count() > 1);
    open_->setEnabled(files_->count() > 0);
    folder_->setEnabled(files_->count() > 0);
    copy_->setEnabled(files_->count() > 0);

    setText(details_, details());
    setText(description_, breakable(book.description.size() > longestDescription
                    ? book.description.left(longestDescription).trimmed() + QStringLiteral("…")
                    : book.description));
    description_->setVisible(!book.description.isEmpty());

    if (!sameBook || coverKey_ != book.cover.coverKey) {
        coverKey_ = book.cover.coverKey;
        cover_->set(book.title, book.authors.value(0));
        covers_.request(book.workId, book.cover);
    }
    if (!sameBook)
        ensureVisible(0, 0);
    selectionCount_ = 0;
    selection_->hide();
    hint_->hide();
    content_->show();
}

QString BookPanel::details() const
{
    QStringList lines;
    const auto line = [&](const QString &label, const QString &html) {
        if (!html.isEmpty())
            lines << QStringLiteral("<b>%1</b> %2").arg(label.toHtmlEscaped(), html);
    };
    const BookView &b = *book_;
    if (b.seriesId) {
        QString text = link(QStringLiteral("serie"), *b.seriesId, b.series);
        if (b.seriesIndex)
            text += tr(", n.º %1").arg(plainNumber(*b.seriesIndex)).toHtmlEscaped();
        line(tr("Serie:"), text);
    }
    if (!b.language.isEmpty())
        line(tr("Idioma:"), languageName(b.language).toHtmlEscaped());
    line(tr("Editorial:"), escaped(b.publisher));
    line(tr("Año:"), b.date.left(4).toHtmlEscaped());
    line(tr("ISBN:"), b.isbn.toHtmlEscaped());
    if (b.rating)
        line(tr("Valoración:"), tr("%1 de 10").arg(*b.rating).toHtmlEscaped());
    QStringList tags;
    for (const NamedRef &t : b.tagRefs)
        tags << link(QStringLiteral("etiqueta"), t.id, t.name);
    line(tr("Etiquetas:"), tags.join(QStringLiteral(", ")));
    if (!b.contents.isEmpty())
        line(tr("Contiene:"), escaped(b.contents.mid(0, 40).join(QStringLiteral(" · "))));

    for (const FileView &file : b.files) {
        if (files_->count() <= 1 && file.state != QLatin1String("desaparecido")) {
            line(tr("Formato:"), QStringLiteral("%1, %2").arg(formatName(file.format), sizeText(file.size)).toHtmlEscaped());
            line(tr("Está en:"),
                escaped(QString(file.collection + QLatin1Char('/') + file.path).section(QLatin1Char('/'), 0, -2)
                        .replace(QLatin1Char('/'), QStringLiteral(" › "))));
        }
        if (file.state == QLatin1String("no disponible"))
            lines << tr("La carpeta de este libro no está disponible ahora.").toHtmlEscaped();
        else if (file.state == QLatin1String("ilegible"))
            lines << tr("Este fichero no se ha podido leer bien.").toHtmlEscaped();
    }
    // Lo que se puede hacer con él, con un enlace.
    const auto note = [&](const QString &text, const QString &action, const QString &label) {
        lines << QStringLiteral("%1 <a href=\"%2:0\">%3</a>").arg(text.toHtmlEscaped(), action, label.toHtmlEscaped());
    };
    if (b.incomplete)
        note(tr("Los datos se han deducido del nombre del fichero y pueden no ser exactos."), QStringLiteral("confirmar"),
            tr("Son correctos"));
    QStringList formats;
    for (int i = 0; i < files_->count(); ++i) {
        const QString format = files_->itemText(i).section(QStringLiteral(" · "), 0, 0);
        if (!formats.contains(format))
            formats << format;
    }
    if (files_->count() > 1)
        note(formats.size() > 1
                ? tr("Este libro está en %Ln formato(s): %1.", nullptr, int(formats.size())).arg(formats.join(QStringLiteral(", ")))
                : tr("Hay varias copias de este libro."),
            QStringLiteral("separar"), tr("No son el mismo libro"));
    if (!b.duplicates.isEmpty())
        note(tr("Parece que está repetido."), QStringLiteral("repetidos"), tr("Ver los repetidos"));
    if (!b.corrected.isEmpty())
        note(tr("Has corregido datos de este libro."), QStringLiteral("restaurar"), tr("Volver a los del fichero"));
    return lines.join(QStringLiteral("<br/>"));
}

void BookPanel::onLink(const QString &text)
{
    if (!book_)
        return;
    const QString kind = text.section(QLatin1Char(':'), 0, 0);
    const qint64 id = text.section(QLatin1Char(':'), 1).toLongLong();
    if (kind == QLatin1String("confirmar")) {
        emit confirmRequested();
        return;
    }
    if (kind == QLatin1String("restaurar")) {
        emit resetRequested();
        return;
    }
    if (kind == QLatin1String("separar")) {
        emit splitRequested();
        return;
    }
    if (kind == QLatin1String("repetidos")) {
        emit duplicatesRequested(QList<qint64> { book_->workId } + book_->duplicates);
        return;
    }
    if (kind == QLatin1String("serie") && book_->seriesId) {
        emit seriesClicked({ *book_->seriesId, book_->series });
        return;
    }
    const QList<NamedRef> list = kind == QLatin1String("autor") ? book_->people : book_->tagRefs;
    for (const NamedRef &ref : list) {
        if (ref.id != id)
            continue;
        if (kind == QLatin1String("autor"))
            emit authorClicked(ref);
        else
            emit tagClicked(ref);
        return;
    }
}

} // namespace libros
