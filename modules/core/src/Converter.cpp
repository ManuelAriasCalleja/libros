#include "libros/Converter.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStandardPaths>

#ifdef Q_OS_WIN
#include <QSettings>
#include <qt_windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif
#ifdef Q_OS_LINUX
#include <sys/prctl.h>
#endif

#include <algorithm>

namespace libros {

namespace {

constexpr int pollInterval = 100; // milisegundos: lo que tarda en hacer caso al parar
constexpr qint64 longestRun = 60 * 60 * 1000; // con un fichero hecho a propósito podría no acabar nunca
constexpr qsizetype longestLine = 4096;
constexpr qsizetype longestText = 500;

const QString &programFile()
{
#ifdef Q_OS_WIN
    static const QString name = QStringLiteral("ebook-convert.exe");
#else
    static const QString name = QStringLiteral("ebook-convert");
#endif
    return name;
}

// Lo que va contando por la consola: «34% Convirtiendo…» y, si no puede, por qué. El idioma es el del
// sistema; el número y el nombre del error, no.
class Output {
public:
    void add(const QByteArray &data)
    {
        pending_ += data;
        qsizetype from = 0;
        for (qsizetype end; (end = pending_.indexOf('\n', from)) >= 0; from = end + 1)
            read(pending_.mid(from, end - from));
        pending_.remove(0, from);
        if (pending_.size() > longestLine)
            pending_.clear();
    }

    void finish()
    {
        read(pending_);
        pending_.clear();
    }

    int percent() const { return percent_; }
    bool isProtected() const { return protected_; }
    bool isDiskFull() const { return diskFull_; }

private:
    void read(const QByteArray &line)
    {
        if (line.contains("DRMError"))
            protected_ = true;
        if (line.startsWith("OSError: [Errno 28]") || line.startsWith("OSError: [WinError 112]"))
            diskFull_ = true;
        const qsizetype sign = line.indexOf('%');
        if (sign < 1 || sign > 3)
            return;
        bool number = false;
        const int value = line.left(sign).toInt(&number);
        if (number)
            percent_ = std::clamp(value, percent_, 100); // no va hacia atrás
    }

    QByteArray pending_;
    int percent_ = 0;
    bool protected_ = false;
    bool diskFull_ = false;
};

// El programa y los que lance él, que para los PDF usa otro: al parar, o si este programa muere, no queda ninguno.
class Family {
public:
#ifdef Q_OS_WIN
    Family()
        : job_(::CreateJobObjectW(nullptr, nullptr))
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits {};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (job_)
            ::SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    }
    ~Family()
    {
        if (job_)
            ::CloseHandle(job_);
    }
    void prepare(QProcess &) { }
    void started(const QProcess &process)
    {
        const HANDLE handle = ::OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(process.processId()));
        if (!handle)
            return;
        if (job_)
            ::AssignProcessToJobObject(job_, handle);
        ::CloseHandle(handle);
    }
    void stop(QProcess &process)
    {
        if (job_)
            ::TerminateJobObject(job_, 1);
        process.kill();
        process.waitForFinished();
    }

private:
    HANDLE job_;
#else
    Family() = default;
    void prepare(QProcess &process)
    {
        process.setChildProcessModifier([] {
            ::setpgid(0, 0);
#ifdef Q_OS_LINUX
            ::prctl(PR_SET_PDEATHSIG, SIGKILL);
#endif
        });
    }
    void started(const QProcess &) { }
    void stop(QProcess &process)
    {
        if (const qint64 id = process.processId(); id > 0)
            ::kill(pid_t(-id), SIGKILL);
        process.kill();
        process.waitForFinished();
    }
#endif
    Q_DISABLE_COPY_MOVE(Family)
};

// Los datos los pone el catálogo, y vienen de cualquier sitio: van sin caracteres de control y no muy largos.
QString argumentText(QString text)
{
    text.removeIf([](QChar c) { return c.category() == QChar::Other_Control && !c.isSpace(); });
    return text.simplified().left(longestText);
}

} // namespace

ConverterPlaces systemConverterPlaces()
{
    ConverterPlaces places;
    const auto addFolder = [&](const QString &folder) {
        if (!folder.isEmpty())
            places.programs << QDir(folder).filePath(programFile());
    };
    if (const QString found = QStandardPaths::findExecutable(programFile()); !found.isEmpty())
        places.programs << found;
#ifdef Q_OS_WIN
    // Su instalador apunta dónde lo ha puesto. Recién instalado no está todavía en el PATH de este programa.
    for (const char *key : { "calibre 64bit", "calibre ARM64", "calibre" }) {
        const QSettings installer(QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\%1\\Installer").arg(QLatin1String(key)),
            QSettings::Registry64Format);
        addFolder(installer.value(QStringLiteral("InstallPath")).toString());
    }
    for (const char *variable : { "ProgramW6432", "ProgramFiles", "ProgramFiles(x86)" }) {
        if (const QString folder = qEnvironmentVariable(variable); !folder.isEmpty())
            addFolder(QDir(folder).filePath(QStringLiteral("Calibre2")));
    }
#else
    addFolder(QStringLiteral("/usr/bin"));
    addFolder(QStringLiteral("/opt/calibre")); // el instalador de su página
    addFolder(QDir::home().filePath(QStringLiteral("calibre-bin/calibre")));
    // Las tiendas de programas de muchos Linux lo instalan con Flatpak.
    places.flatpak = QStandardPaths::findExecutable(QStringLiteral("flatpak"));
    const QString app = QStringLiteral("flatpak/exports/bin/com.calibre_ebook.calibre");
    places.flatpaks << QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QLatin1Char('/') + app
                    << QStringLiteral("/var/lib/") + app;
#endif
    return places;
}

std::optional<Converter> findConverter(const ConverterPlaces &places)
{
    for (const QString &program : places.programs) {
        const QFileInfo info(program);
        if (info.isFile() && info.isExecutable())
            return Converter { info.absoluteFilePath(), {} };
    }
    if (!places.flatpak.isEmpty()) {
        for (const QString &exported : places.flatpaks) {
            if (QFileInfo::exists(exported))
                return Converter { places.flatpak, QFileInfo(exported).fileName() };
        }
    }
    return std::nullopt;
}

std::optional<Converter> installedConverter() { return findConverter(systemConverterPlaces()); }

ConversionResult runConverter(const Converter &converter, const ConversionJob &job, const std::atomic<bool> *cancel,
    const std::function<void(int percent)> &progress)
{
    // Con una configuración vacía no depende de lo que haya en la del usuario, complementos incluidos; y lo que
    // deje a medias, si se le para, se borra con la carpeta.
    const QDir work(job.workFolder);
    const QList<std::pair<QString, QString>> variables {
        { QStringLiteral("CALIBRE_CONFIG_DIRECTORY"), work.filePath(QStringLiteral("config")) },
        { QStringLiteral("CALIBRE_TEMP_DIR"), work.filePath(QStringLiteral("temp")) },
    };
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    QStringList arguments;
    if (!converter.flatpakApp.isEmpty())
        arguments << QStringLiteral("run") << QStringLiteral("--command=ebook-convert")
                  << QStringLiteral("--die-with-parent");
    for (const auto &[name, folder] : variables) {
        if (!work.mkpath(folder))
            return ConversionResult::Failed;
        environment.insert(name, folder);
        if (!converter.flatpakApp.isEmpty())
            arguments << QStringLiteral("--env=%1=%2").arg(name, folder);
    }
    if (!converter.flatpakApp.isEmpty())
        arguments << converter.flatpakApp;
    arguments << job.source << job.target;
    // Pegados a la opción: un título puede empezar por un guion.
    if (const QString title = argumentText(job.title); !title.isEmpty())
        arguments << QStringLiteral("--title=") + title;
    if (const QString authors = argumentText(job.authors); !authors.isEmpty())
        arguments << QStringLiteral("--authors=") + authors;
    // Sin él pone «Desconocido», y en el eReader saldrían todos juntos.
    if (const QString sort = argumentText(job.authorSort); !sort.isEmpty())
        arguments << QStringLiteral("--author-sort=") + sort;
    // Los nombres van separados por «&»; él también los partiría por «and» y «with».
    QFile tweaks(work.filePath(QStringLiteral("config/tweaks.json")));
    if (!tweaks.open(QIODevice::WriteOnly) || tweaks.write(R"json({"authors_split_regex": "(?!)"})json") < 0)
        return ConversionResult::Failed;
    tweaks.close();

    QProcess process;
    process.setProgram(converter.program);
    process.setArguments(arguments);
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(job.workFolder);
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.setStandardInputFile(QProcess::nullDevice());
    Family family;
    family.prepare(process);
    process.start();
    if (!process.waitForStarted())
        return ConversionResult::NotStarted;
    family.started(process);

    Output output;
    int reported = -1;
    QElapsedTimer running;
    running.start();
    while (process.state() != QProcess::NotRunning) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            family.stop(process);
            return ConversionResult::Cancelled;
        }
        if (running.elapsed() > longestRun) {
            family.stop(process);
            return ConversionResult::Failed;
        }
        // Si ha cerrado su salida, lo primero vuelve enseguida.
        if (!process.waitForReadyRead(pollInterval) && process.state() != QProcess::NotRunning)
            process.waitForFinished(pollInterval);
        output.add(process.readAll());
        if (progress && output.percent() != reported) {
            reported = output.percent();
            progress(reported);
        }
    }
    output.add(process.readAll());
    output.finish();
    if (process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
        return ConversionResult::Ok;
    if (output.isDiskFull())
        return ConversionResult::NoSpace;
    return output.isProtected() ? ConversionResult::Protected : ConversionResult::Failed;
}

} // namespace libros
