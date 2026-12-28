#include "ScanBar.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QLocale>

#include <algorithm>
#include <utility>

namespace libros {

namespace {

constexpr double fontScale = 1.2;

} // namespace

ScanBar::ScanBar(QWidget *parent)
    : QWidget(parent)
{
    work_ = new QWidget(this);
    noticesBox_ = new QWidget(this);
    count_ = new QLabel(work_);
    message_ = new QLabel(work_);
    message_->setTextFormat(Qt::PlainText);
    // Un nombre de colección muy largo no debe ensanchar la ventana.
    message_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    undo_ = new QLabel(work_);
    duplicatesLabel_ = new QLabel(noticesBox_);
    issuesLabel_ = new QLabel(noticesBox_);
    for (QLabel *label : { undo_, duplicatesLabel_, issuesLabel_ }) {
        label->setTextFormat(Qt::RichText);
        label->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
        label->hide();
    }
    progress_ = new QProgressBar(work_);
    progress_->setMaximumWidth(200);
    progress_->setTextVisible(false);
    progress_->hide();
    stop_ = new QPushButton(work_);
    stop_->hide();

    auto *workRow = new QHBoxLayout(work_);
    workRow->setContentsMargins(0, 0, 0, 0);
    workRow->addWidget(count_);
    workRow->addSpacing(12);
    workRow->addWidget(undo_);
    workRow->addWidget(message_, 1);
    workRow->addWidget(progress_);
    workRow->addWidget(stop_);
    notices_ = new QBoxLayout(QBoxLayout::LeftToRight, noticesBox_);
    notices_->setContentsMargins(0, 0, 0, 0);
    notices_->setSpacing(12);
    notices_->addWidget(duplicatesLabel_);
    notices_->addWidget(issuesLabel_);
    noticesBox_->hide();
    rows_ = new QBoxLayout(QBoxLayout::LeftToRight, this);
    rows_->setContentsMargins(8, 2, 8, 2);
    rows_->addWidget(work_, 1);
    rows_->addWidget(noticesBox_);

    connect(stop_, &QPushButton::clicked, this, &ScanBar::stopRequested);
    connect(undo_, &QLabel::linkActivated, this, [this](const QString &link) {
        if (link == QLatin1String("rehacer"))
            emit redoRequested();
        else
            emit undoRequested();
    });
    connect(duplicatesLabel_, &QLabel::linkActivated, this, &ScanBar::duplicatesRequested);
    connect(issuesLabel_, &QLabel::linkActivated, this, &ScanBar::issuesRequested);
    retranslate();
}

void ScanBar::retranslate()
{
    stop_->setText(tr("Parar"));
    progress_->setAccessibleName(tr("Progreso"));
    if (outcome_)
        message_->setText(outcomeText());
    updateIssues();
}

void ScanBar::setBaseFont(const QFont &font)
{
    QFont larger = font;
    if (font.pointSizeF() > 0)
        larger.setPointSizeF(font.pointSizeF() * fontScale);
    setFont(larger);
}

QSize ScanBar::minimumSizeHint() const
{
    const QMargins margins = rows_->contentsMargins();
    int width = work_->minimumSizeHint().width();
    for (const QLabel *label : { duplicatesLabel_, issuesLabel_ }) {
        if (!label->isHidden())
            width = std::max(width, label->sizeHint().width());
    }
    return { width + margins.left() + margins.right(), rows_->totalMinimumSize().height() };
}

bool ScanBar::event(QEvent *event)
{
    if (event->type() == QEvent::Resize || event->type() == QEvent::LayoutRequest)
        arrange();
    return QWidget::event(event);
}

void ScanBar::arrange()
{
    const int room = width() - rows_->contentsMargins().left() - rows_->contentsMargins().right();
    int notices = 0;
    for (const QLabel *label : { duplicatesLabel_, issuesLabel_ }) {
        if (!label->isHidden())
            notices += label->sizeHint().width() + (notices ? notices_->spacing() : 0);
    }
    const int work = work_->minimumSizeHint().width() + (message_->text().isEmpty() ? 0 : message_->sizeHint().width());
    const auto turn = [](QBoxLayout *layout, bool sideBySide) {
        const auto direction = sideBySide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        if (layout->direction() != direction)
            layout->setDirection(direction);
    };
    turn(notices_, notices <= room);
    turn(rows_, work + rows_->spacing() + notices <= room);
}

void ScanBar::setCount(const QString &text) { count_->setText(text); }

void ScanBar::showMessage(const QString &text)
{
    outcome_.reset();
    message_->setText(text);
}

void ScanBar::showChange(const QString &text, Link link)
{
    undo_->setVisible(!text.isEmpty());
    const QString label = link == Link::Undo ? tr("Deshacer") : link == Link::Redo ? tr("Rehacer") : QString();
    undo_->setText(label.isEmpty() ? text.toHtmlEscaped()
                                   : QStringLiteral("%1 <a href=\"%2\">%3</a>")
                                         .arg(text.toHtmlEscaped(),
                                             link == Link::Undo ? QStringLiteral("deshacer") : QStringLiteral("rehacer"),
                                             label.toHtmlEscaped()));
}

void ScanBar::setDuplicates(int groups)
{
    duplicates_ = groups;
    updateIssues();
}

void ScanBar::start(const QString &collection)
{
    outcome_.reset();
    message_->setText(tr("Buscando libros en «%1»…").arg(collection));
    progress_->setRange(0, 0);
    progress_->show();
    stop_->show();
    scanning_ = true;
    updateIssues(); // lo que hay que decir se dice al acabar: ahora hace falta el sitio
}

void ScanBar::progress(const QString &collection, const ScanProgress &p)
{
    const QLocale locale;
    switch (p.stage) {
    case ScanProgress::Stage::Walking:
        message_->setText(p.done > 0
                ? tr("Buscando libros en «%1»: %2").arg(collection, locale.toString(p.done))
                : tr("Buscando libros en «%1»…").arg(collection));
        progress_->setRange(0, 0);
        return;
    case ScanProgress::Stage::Matching:
        message_->setText(tr("Comprobando los cambios en «%1»…").arg(collection));
        break;
    case ScanProgress::Stage::Reading:
        message_->setText(tr("Leyendo los libros de «%1»: %2 de %3")
                .arg(collection, locale.toString(p.done), locale.toString(p.total)));
        break;
    case ScanProgress::Stage::Hashing:
        message_->setText(tr("Buscando libros repetidos…"));
        break;
    }
    progress_->setRange(0, int(p.total));
    progress_->setValue(int(p.done));
}

void ScanBar::done(const QString &collection, const ScanSummary &summary)
{
    current_.added += summary.added;
    current_.missing += summary.missing;
    current_.cancelled = current_.cancelled || summary.cancelled;
    if (summary.busy)
        current_.busy << collection;
    else if (!summary.available)
        current_.unavailable << collection;
}

void ScanBar::finish(qint64 issues)
{
    progress_->hide();
    stop_->hide();
    scanning_ = false;
    outcome_ = std::exchange(current_, {});
    message_->setText(outcomeText());
    setIssues(issues);
}

QString ScanBar::outcomeText() const
{
    QStringList parts;
    if (!outcome_->unavailable.isEmpty())
        parts << tr("«%1» no está disponible ahora; sus libros siguen en la lista.")
                     .arg(outcome_->unavailable.join(QStringLiteral("», «")));
    if (!outcome_->busy.isEmpty())
        parts << tr("Otro programa está poniendo al día «%1».").arg(outcome_->busy.join(QStringLiteral("», «")));
    if (outcome_->added > 0)
        parts << tr("Se han encontrado %Ln libro(s) nuevo(s).", nullptr, int(outcome_->added));
    if (outcome_->missing > 0)
        parts << tr("%Ln libro(s) ya no está(n) en su carpeta.", nullptr, int(outcome_->missing));
    if (outcome_->cancelled)
        parts << tr("La búsqueda de libros se ha parado; seguirá la próxima vez.");
    return parts.join(QLatin1Char(' '));
}

void ScanBar::setIssues(qint64 issues)
{
    issues_ = issues;
    updateIssues();
}

void ScanBar::updateIssues()
{
    duplicatesLabel_->setVisible(duplicates_ > 0 && !scanning_);
    if (duplicates_ > 0)
        duplicatesLabel_->setText(tr("Parece que hay %Ln libro(s) repetido(s).", nullptr, duplicates_).toHtmlEscaped()
            + QStringLiteral(" <a href=\"lista\">%1</a>").arg(tr("Ver").toHtmlEscaped()));
    issuesLabel_->setVisible(issues_ > 0 && !scanning_);
    if (issues_ > 0)
        issuesLabel_->setText(tr("Hay %Ln libro(s) con algún problema.", nullptr, int(issues_)).toHtmlEscaped()
            + QStringLiteral(" <a href=\"lista\">%1</a>").arg(tr("Ver lista").toHtmlEscaped()));
    noticesBox_->setVisible(!duplicatesLabel_->isHidden() || !issuesLabel_->isHidden());
}

} // namespace libros
