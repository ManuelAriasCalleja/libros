#include "ScanBar.hpp"

#include <QHBoxLayout>
#include <QLocale>

namespace libros {

ScanBar::ScanBar(QWidget *parent)
    : QWidget(parent)
{
    count_ = new QLabel(this);
    message_ = new QLabel(this);
    message_->setTextFormat(Qt::PlainText);
    // Un nombre de colección muy largo no debe ensanchar la ventana.
    message_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    issuesLabel_ = new QLabel(this);
    issuesLabel_->setTextFormat(Qt::RichText);
    issuesLabel_->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    issuesLabel_->hide();
    progress_ = new QProgressBar(this);
    progress_->setMaximumWidth(200);
    progress_->setTextVisible(false);
    progress_->hide();
    stop_ = new QPushButton(this);
    stop_->hide();

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(8, 2, 8, 2);
    layout->addWidget(count_);
    layout->addSpacing(12);
    layout->addWidget(message_, 1);
    layout->addWidget(issuesLabel_);
    layout->addWidget(progress_);
    layout->addWidget(stop_);

    connect(stop_, &QPushButton::clicked, this, &ScanBar::stopRequested);
    connect(issuesLabel_, &QLabel::linkActivated, this, &ScanBar::issuesRequested);
    retranslate();
}

void ScanBar::retranslate()
{
    stop_->setText(tr("Parar"));
    progress_->setAccessibleName(tr("Progreso"));
    updateIssues();
}

void ScanBar::setCount(const QString &text) { count_->setText(text); }

void ScanBar::showMessage(const QString &text) { message_->setText(text); }

void ScanBar::start(const QString &collection)
{
    message_->setText(tr("Buscando libros en «%1»…").arg(collection));
    progress_->setRange(0, 0);
    progress_->show();
    stop_->show();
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
    added_ += summary.added;
    missing_ += summary.missing;
    cancelled_ = cancelled_ || summary.cancelled;
    if (!summary.available)
        unavailable_ << collection;
}

void ScanBar::finish(qint64 issues)
{
    progress_->hide();
    stop_->hide();
    QStringList parts;
    if (!unavailable_.isEmpty())
        parts << tr("«%1» no está disponible ahora; sus libros siguen en la lista.")
                     .arg(unavailable_.join(QStringLiteral("», «")));
    if (added_ > 0)
        parts << tr("Se han encontrado %n libro(s) nuevo(s).", nullptr, int(added_));
    if (missing_ > 0)
        parts << tr("%n libro(s) ya no está(n) en su carpeta.", nullptr, int(missing_));
    if (cancelled_)
        parts << tr("La búsqueda de libros se ha parado; seguirá la próxima vez.");
    message_->setText(parts.join(QLatin1Char(' ')));
    added_ = missing_ = 0;
    cancelled_ = false;
    unavailable_.clear();
    setIssues(issues);
}

void ScanBar::setIssues(qint64 issues)
{
    issues_ = issues;
    updateIssues();
}

void ScanBar::updateIssues()
{
    issuesLabel_->setVisible(issues_ > 0);
    if (issues_ > 0)
        issuesLabel_->setText(tr("Hay %n libro(s) con algún problema.", nullptr, int(issues_)).toHtmlEscaped()
            + QStringLiteral(" <a href=\"lista\">%1</a>").arg(tr("Ver lista").toHtmlEscaped()));
}

} // namespace libros
