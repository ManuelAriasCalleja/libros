// Hace de «ebook-convert» de Calibre en las pruebas: se le llama igual y dice lo mismo. Lo que pasa depende de
// lo que haya en el fichero que tiene que convertir.

#include "EpubBuilder.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QThread>

#include <cstdio>

using namespace libros::test;

namespace {

void say(const QByteArray &line)
{
    std::fwrite(line.constData(), 1, size_t(line.size()), stdout);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

bool write(const QString &path, const QByteArray &data)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QStringList arguments = app.arguments().mid(1);
    // Con Flatpak, delante va lo suyo, y el entorno le llega así.
    if (arguments.value(0) == QLatin1String("run")) {
        arguments.removeFirst();
        while (arguments.value(0).startsWith(QLatin1String("--"))) {
            const QString option = arguments.takeFirst();
            if (option.startsWith(QLatin1String("--env="))) {
                const QString variable = option.mid(6);
                qputenv(
                    variable.section(QLatin1Char('='), 0, 0).toUtf8(), variable.section(QLatin1Char('='), 1).toUtf8());
            }
        }
        if (arguments.isEmpty() || arguments.takeFirst() != QLatin1String("com.calibre_ebook.calibre"))
            return 4;
    }
    if (const QString log = qEnvironmentVariable("FAKE_CONVERT_LOG"); !log.isEmpty()) {
        QFile file(log);
        if (file.open(QIODevice::Append))
            file.write(arguments.join(QLatin1Char('\t')).toUtf8() + '\n');
        QFile::copy(QDir(qEnvironmentVariable("CALIBRE_CONFIG_DIRECTORY")).filePath(QStringLiteral("tweaks.json")),
            QFileInfo(log).dir().filePath(QStringLiteral("ajustes de Calibre")));
    }
    for (const char *name : { "CALIBRE_CONFIG_DIRECTORY", "CALIBRE_TEMP_DIR" }) {
        const QString folder = qEnvironmentVariable(name);
        if (!QFileInfo(folder).isDir() || !write(QDir(folder).filePath(QStringLiteral("resto")), "x"))
            return 3;
    }

    QString title, authors;
    for (const QString &argument : arguments.mid(2)) {
        if (argument.startsWith(QLatin1String("--title=")))
            title = argument.mid(8);
        else if (argument.startsWith(QLatin1String("--authors=")))
            authors = argument.mid(10);
        else if (argument.startsWith(QLatin1String("--author-sort=")))
            continue;
        else
            return 2;
    }
    QFile source(arguments.value(0));
    if (!source.open(QIODevice::ReadOnly))
        return 1;
    const QByteArray data = source.readAll();
    const QString target = arguments.value(1);

    say("1% Convirtiendo entrada a HTML...");
    if (data.contains("FALLA")) {
        say("Traceback (most recent call last):\ncalibre.ebooks.mobi.MobiError: Unknown book type");
        return 1;
    }
    if (data.contains("PROTEGIDO")) {
        say("Traceback (most recent call last):\ncalibre.ebooks.DRMError: El faro");
        return 1;
    }
    if (data.contains("SINSITIO")) {
        say("Traceback (most recent call last):\nOSError: [Errno 28] No queda espacio en el dispositivo");
        return 1;
    }
    if (data.contains("MENTIRA"))
        return 0;
    if (data.contains("BASURA"))
        return write(target, "esto no es un epub") ? 0 : 1;
    if (data.contains("LENTO")) {
        write(target, "a medias");
        QThread::sleep(120);
        return 0;
    }
    if (data.contains("CHARLA")) {
        // Mucho, y sin ningún salto de línea.
        for (int i = 0; i < 200; ++i)
            std::fwrite(QByteArray(10'000, 'x').constData(), 1, 10'000, stdout);
        say("");
    }
    say("34% Aplicando transformaciones al libro...");
    say("\testo no es 99% de nada");
    say("67% Creando el EPUB...");
    return write(target, simpleEpub(title, authors, data)) ? 0 : 1;
}
