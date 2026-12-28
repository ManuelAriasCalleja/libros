#include "ConvertDialog.hpp"

#include "CalibreHelp.hpp"
#include "LanguageNames.hpp"
#include "PlainText.hpp"

#include <QClipboard>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLocale>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

namespace libros {

namespace {

// Lo que hay antes de la carpeta personal no le dice nada a nadie (I-5).
QString shortPath(const QString &folder)
{
    const QString home = QDir::homePath() + QLatin1Char('/');
    return QDir::toNativeSeparators(folder.startsWith(home) ? folder.mid(home.size()) : folder);
}

} // namespace

ConvertDialog::ConvertDialog(
    Library &library, const QList<qint64> &workIds, const QStringList &folders, const QString &name, QWidget *parent)
    : QDialog(parent)
    , library_(library)
    , workIds_(workIds)
    , folders_(folders)
    , name_(name)
{
    setWindowTitle(tr("Convertir a EPUB"));
    askFolder = [this](const QString &current) {
        return QFileDialog::getExistingDirectory(this, tr("¿Dónde quieres guardar los libros convertidos?"), current);
    };
    openPage = [](const QString &url) { QDesktopServices::openUrl(QUrl(url)); };

    text_ = new QLabel(this);
    text_->setTextFormat(Qt::PlainText); // lleva títulos y nombres de carpetas
    text_->setWordWrap(true);
    command_ = new QLineEdit(this);
    command_->setReadOnly(true);
    command_->setAccessibleName(tr("Orden para instalar Calibre"));
    copyCommand_ = new QPushButton(tr("Copiar la &orden"), this);
    copyCommand_->setAutoDefault(false);
    place_ = new QLabel(this);
    place_->setTextFormat(Qt::PlainText);
    place_->setWordWrap(true);
    changeFolder_ = new QPushButton(tr("C&ambiar…"), this);
    changeFolder_->setAccessibleName(tr("Cambiar la carpeta"));
    changeFolder_->setAutoDefault(false);
    note_ = new QLabel(this);
    note_->setTextFormat(Qt::PlainText);
    note_->setWordWrap(true);
    progress_ = new QProgressBar(this);
    progress_->setTextVisible(false);
    progress_->setAccessibleName(tr("Progreso"));
    skipped_ = new QListWidget(this);
    skipped_->setSelectionMode(QAbstractItemView::NoSelection);
    skipped_->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(this);
    page_ = buttons->addButton(tr("&Ir a la página de Calibre"), QDialogButtonBox::ActionRole);
    check_ = buttons->addButton(tr("&Ya está instalado"), QDialogButtonBox::ActionRole);
    convert_ = buttons->addButton(tr("&Convertir"), QDialogButtonBox::ActionRole);
    join_ = buttons->addButton(QString(), QDialogButtonBox::ActionRole);
    show_ = buttons->addButton(tr("&Mostrar en carpeta"), QDialogButtonBox::ActionRole);
    close_ = buttons->addButton(tr("Cancelar"), QDialogButtonBox::RejectRole);
    close_->setAutoDefault(false);

    auto *commandRow = new QHBoxLayout;
    commandRow->addWidget(command_, 1);
    commandRow->addWidget(copyCommand_);
    auto *folderRow = new QHBoxLayout;
    folderRow->addWidget(place_, 1);
    folderRow->addWidget(changeFolder_);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(text_);
    layout->addLayout(commandRow);
    layout->addLayout(folderRow);
    layout->addWidget(progress_);
    layout->addWidget(skipped_, 1); // justo debajo de lo que la anuncia, que es el final de `text_`
    layout->addWidget(note_);
    layout->addStretch(0);
    layout->addWidget(buttons);
    setMinimumWidth(fontMetrics().averageCharWidth() * 72);

    connect(
        copyCommand_, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(command_->text()); });
    connect(page_, &QPushButton::clicked, this, [this] { openPage(calibreHelp(installPlatform()).page); });
    connect(check_, &QPushButton::clicked, this, [this] {
        asked_ = true;
        look();
    });
    connect(changeFolder_, &QPushButton::clicked, this, &ConvertDialog::chooseFolder);
    connect(convert_, &QPushButton::clicked, this, &ConvertDialog::start);
    connect(join_, &QPushButton::clicked, this, &ConvertDialog::join);
    connect(show_, &QPushButton::clicked, this, [this] { emit showRequested(made_); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(&library_, &Library::converterReady, this, &ConvertDialog::onConverter);
    connect(&library_, &Library::conversionProgress, this, &ConvertDialog::showProgress);
    connect(&library_, &Library::conversionDone, this, &ConvertDialog::finish);
    connect(&library_, &Library::copiesJoined, this, &ConvertDialog::onJoined);
    look();
}

// Lo que se ve en cada momento; los textos los pone quien cambia de uno a otro.
void ConvertDialog::setStage(Stage stage)
{
    stage_ = stage;
    const bool missing = stage == Stage::Missing;
    command_->setVisible(missing && !command_->text().isEmpty());
    copyCommand_->setVisible(missing && !command_->text().isEmpty());
    page_->setVisible(missing && !calibreHelp(installPlatform()).page.isEmpty());
    check_->setVisible(missing);
    place_->setVisible(stage == Stage::Choosing);
    changeFolder_->setVisible(stage == Stage::Choosing);
    convert_->setVisible(stage == Stage::Choosing);
    note_->setVisible((missing || stage == Stage::Choosing || stage == Stage::Finished) && !note_->text().isEmpty());
    progress_->setVisible(stage == Stage::Looking || stage == Stage::Converting);
    join_->setVisible(stage == Stage::Finished && !copies_.isEmpty());
    show_->setVisible(stage == Stage::Finished && !made_.isEmpty());
    skipped_->setVisible(stage == Stage::Finished && skipped_->count() > 0);
    text_->setMinimumHeight(stage == Stage::Converting ? fontMetrics().lineSpacing() * 2 : 0); // que no baile
    close_->setText(stage == Stage::Converting ? tr("Parar")
            : stage == Stage::Finished         ? tr("Cerrar")
                                               : tr("Cancelar"));
    fit();
}

// El diálogo no crece solo cuando un texto pasa a ocupar más líneas.
void ConvertDialog::fit()
{
    layout()->activate();
    adjustSize();
}

void ConvertDialog::look()
{
    text_->setText(tr("Buscando Calibre…"));
    progress_->setRange(0, 0);
    setStage(Stage::Looking);
    library_.loadConverter(folders_, name_);
}

void ConvertDialog::onConverter(bool installed, const ConversionPlace &place)
{
    if (stage_ == Stage::Choosing && placing_) {
        // Si la elegida no vale, sigue la que había.
        placing_ = false;
        changeFolder_->setEnabled(true);
        if (!place.folder.isEmpty())
            folder_ = place.folder;
        showChoosing(!place.folder.isEmpty() ? QString()
                : place.collection.isEmpty() ? tr("En esa carpeta no se puede guardar. Elige otra.")
                                             : insideText(place.collection));
        return;
    }
    if (stage_ != Stage::Looking)
        return;
    if (folder_.isEmpty())
        folder_ = place.folder;
    if (installed)
        showChoosing();
    else
        showMissing();
}

void ConvertDialog::showMissing()
{
    const InstallHelp help = calibreHelp(installPlatform());
    QStringList parts { tr(
        "Para convertir libros hace falta Calibre, un programa gratuito que no está instalado en este "
        "ordenador. Se instala así:") };
    for (qsizetype i = 0; i < help.steps.size(); ++i)
        parts << QStringLiteral("%1. %2").arg(QString::number(i + 1), help.steps[i]);
    text_->setText(parts.join(QStringLiteral("\n\n")));
    command_->setText(help.command);
    note_->setText(asked_ ? tr("Todavía no se encuentra Calibre. Si se está instalando, espera a que acabe y vuelve a "
                               "pulsar «Ya está instalado».")
                          : QString());
    setStage(Stage::Missing);
    QPushButton *next = help.page.isEmpty() || asked_ ? check_ : page_;
    next->setDefault(true);
    next->setFocus();
}

void ConvertDialog::showChoosing(const QString &warning)
{
    text_->setText(tr("Se va a hacer una copia en EPUB de %Ln libro(s). Los originales se quedan como están.", nullptr,
        int(workIds_.size())));
    place_->setText(folder_.isEmpty()
            ? tr("Elige la carpeta donde quieres guardarla.")
            : tr("Se guardará en «%1», y saldrá en la lista de libros.").arg(breakable(shortPath(folder_))));
    note_->setText(warning.isEmpty() ? tr("Los PDF y los cómics pueden verse peor que el original.") : warning);
    convert_->setEnabled(!folder_.isEmpty());
    setStage(Stage::Choosing);
    QPushButton *next = folder_.isEmpty() || !warning.isEmpty() ? changeFolder_ : convert_;
    next->setDefault(true);
    next->setFocus();
}

void ConvertDialog::chooseFolder()
{
    const QString chosen = askFolder(folder_);
    if (chosen.isEmpty() || stage_ != Stage::Choosing)
        return;
    // Dentro se hace una carpeta propia; lo decide el núcleo, que es quien sabe dónde se puede.
    placing_ = true;
    changeFolder_->setEnabled(false);
    convert_->setEnabled(false);
    library_.loadConverter({ chosen }, name_);
}

void ConvertDialog::start()
{
    if (stage_ != Stage::Choosing || placing_ || folder_.isEmpty())
        return;
    text_->setText(tr("Preparando la conversión…"));
    progress_->setRange(0, 0);
    setStage(Stage::Converting);
    library_.convertToEpub(workIds_, folder_);
}

void ConvertDialog::showProgress(const ConversionProgress &p)
{
    if (stage_ != Stage::Converting || !close_->isEnabled())
        return;
    const QLocale locale;
    const QString title = fontMetrics().elidedText(p.title, Qt::ElideRight, fontMetrics().averageCharWidth() * 50);
    text_->setText(tr("Convirtiendo «%1»: %2 de %3")
            .arg(title, locale.toString(std::min(p.done + 1, p.total)), locale.toString(p.total)));
    progress_->setRange(0, 1000);
    progress_->setValue(p.total > 0 ? int((double(p.done) + double(p.percent) / 100) / double(p.total) * 1000) : 0);
}

void ConvertDialog::reject()
{
    if (stage_ != Stage::Converting) {
        QDialog::reject();
        return;
    }
    library_.cancelConversion();
    close_->setEnabled(false); // hasta que diga qué se ha convertido
    text_->setText(tr("Parando la conversión…"));
}

void ConvertDialog::finish(const ConversionSummary &summary)
{
    if (stage_ != Stage::Converting)
        return;
    close_->setEnabled(true);
    using Stop = ConversionSummary::Stop;
    // Si no se ha hecho nada y tiene arreglo, se arregla aquí mismo.
    if (summary.converted == 0 && (summary.stop == Stop::InsideCollection || summary.stop == Stop::NotWritable)) {
        showChoosing(stopText(summary));
        return;
    }
    if (summary.converted == 0 && summary.stop == Stop::NoConverter) {
        asked_ = false;
        showMissing();
        return;
    }
    if (summary.converted > 0)
        emit folderUsed(folder_);
    made_ = summary.file;

    QStringList parts;
    if (summary.converted > 0)
        parts << tr("Se han convertido %Ln libro(s), y están en «%1».", nullptr, summary.converted)
                     .arg(breakable(shortPath(folder_)));
    if (summary.already > 0)
        parts << tr("%Ln libro(s) ya estaba(n) convertido(s) en esa carpeta.", nullptr, summary.already);
    if (summary.alreadyEpub > 0)
        parts << tr("%Ln libro(s) ya está(n) en EPUB, y no hace falta convertirlo(s).", nullptr, summary.alreadyEpub);
    if (!summary.folder.isEmpty())
        parts << (summary.collection.isEmpty()
                ? tr("No se han podido añadir a la lista de libros. La próxima vez que conviertas alguno se volverá a "
                     "intentar.")
                : tr("Los convertidos salen en la lista de libros, en la colección «%1».")
                      .arg(breakable(summary.collection)));
    if (const QString stop = stopText(summary); !stop.isEmpty())
        parts << stop;
    if (!summary.skipped.isEmpty())
        parts << tr("No se han podido convertir %Ln libro(s):", nullptr, int(summary.skipped.size()));
    if (parts.isEmpty())
        parts << tr("Esos libros ya no están en el catálogo.");
    text_->setText(parts.join(QStringLiteral("\n\n")));
    for (const UnconvertedBook &book : summary.skipped)
        skipped_->addItem(tr("%1: %2").arg(breakable(book.title), reasonText(book)));
    // Sin colección no van a entrar en el catálogo, y no hay qué juntar.
    copies_ = summary.collection.isEmpty() ? QList<ConvertedCopy>() : summary.copies;
    join_->setText(tr("&Ponerlo(s) junto a su(s) original(es)", nullptr, int(copies_.size())));
    note_->setText(copies_.isEmpty()
            ? QString()
            : tr("Ahora el original y su EPUB salen como dos libros. Si los pones juntos serán uno solo, con todos sus "
                 "formatos, y se puede deshacer."));
    setStage(Stage::Finished);
    close_->setDefault(true);
    close_->setFocus();
}

void ConvertDialog::join()
{
    if (copies_.isEmpty() || !join_->isEnabled())
        return;
    // Se hace cuando acabe el escaneo, que puede tardar si había otro en marcha; aunque se cierre esto.
    note_->setText(tr("Poniéndolos juntos… Puedes cerrar esta ventana: se hará igual."));
    fit();
    close_->setFocus();
    join_->setEnabled(false);
    library_.joinCopies(copies_);
}

void ConvertDialog::onJoined(int joined, int asked)
{
    if (stage_ != Stage::Finished || copies_.isEmpty() || join_->isEnabled())
        return;
    copies_.clear();
    QStringList parts;
    if (joined > 0)
        parts << tr("%Ln libro(s) ya está(n) junto a su(s) original(es). Se puede deshacer en el menú Editar.", nullptr,
            joined);
    if (joined < asked)
        parts << tr("%Ln libro(s) no se ha(n) podido juntar. Mira en «Libros repetidos», en el menú Editar.", nullptr,
            asked - joined);
    note_->setText(parts.join(QStringLiteral("\n\n")));
    setStage(Stage::Finished);
    close_->setFocus(); // al quitar el botón, se va a otro sitio
}

QString ConvertDialog::insideText(const QString &collection) const
{
    return tr("Esa carpeta es parte de la colección «%1», y el programa no guarda nada entre tus libros. Elige otra.")
        .arg(breakable(collection));
}

QString ConvertDialog::stopText(const ConversionSummary &summary) const
{
    switch (summary.stop) {
    case ConversionSummary::Stop::None:
        break;
    case ConversionSummary::Stop::Cancelled:
        return tr("La conversión se ha parado.");
    case ConversionSummary::Stop::NoConverter:
        return tr("Calibre ha dejado de funcionar. Vuelve a instalarlo e inténtalo otra vez.");
    case ConversionSummary::Stop::NoSpace:
        return tr("No queda sitio en el disco para seguir. Lo que ya está convertido no se repite.");
    case ConversionSummary::Stop::NotWritable:
        return tr("En esa carpeta no se puede guardar. Elige otra.");
    case ConversionSummary::Stop::InsideCollection:
        return insideText(summary.collection);
    case ConversionSummary::Stop::Failed:
        return tr("No se ha podido completar la conversión.");
    }
    return {};
}

QString ConvertDialog::reasonText(const UnconvertedBook &book) const
{
    switch (book.reason) {
    case UnconvertedBook::Reason::Format:
        return tr("está en %1, que Calibre no convierte").arg(formatName(book.formats.join(QStringLiteral(", "))));
    case UnconvertedBook::Reason::Protected:
        return tr("está protegido contra copia");
    case UnconvertedBook::Reason::Unavailable:
        return tr("su carpeta no está disponible ahora");
    case UnconvertedBook::Reason::ReadError:
        return tr("no se ha podido leer");
    case UnconvertedBook::Reason::Failed:
        return tr("Calibre no ha podido convertirlo; puede que esté estropeado");
    }
    return {};
}

} // namespace libros
