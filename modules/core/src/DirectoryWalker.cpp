#include "libros/DirectoryWalker.hpp"

#include "NativePath.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <filesystem>
#include <system_error>
#include <vector>

namespace libros {

namespace fs = std::filesystem;

namespace {

// Por si hay enlaces que forman un ciclo y que el sistema no presenta como enlaces (las
// «junctions» de Windows con algunas bibliotecas).
constexpr int maxDepth = 100;

// El nombre, y si se puede volver de él al original: en Linux un nombre es una ristra de
// octetos cualquiera, y puede no ser texto válido.
QString fromNativeName(const fs::path &name, bool &valid)
{
#ifdef Q_OS_WIN
    valid = true;
    return QString::fromStdWString(name.native());
#else
    const QByteArray raw = QByteArray::fromStdString(name.native());
    const QString decoded = QFile::decodeName(raw);
    valid = QFile::encodeName(decoded) == raw;
    return decoded;
#endif
}

// Papeleras y carpetas del sistema: lo que hay en ellas no son libros de la colección.
bool isSystemFolder(const QString &name)
{
    return name.compare(QLatin1String("$RECYCLE.BIN"), Qt::CaseInsensitive) == 0
        || name.compare(QLatin1String("System Volume Information"), Qt::CaseInsensitive) == 0;
}

struct Pending {
    fs::path absolute;
    QString relative;
    int depth;
};

} // namespace

WalkResult walkCollection(const QString &root, const std::function<bool(const QString &)> &accept,
    const std::atomic<bool> *cancel, const std::function<void(qint64)> &progress)
{
    WalkResult result;
    const QFileInfo rootInfo(root);
    if (!rootInfo.isDir())
        return result;

    std::vector<Pending> stack;
    stack.push_back({ toNativePath(root), QString(), 0 });
    const QString prefix = QDir::cleanPath(root) + (QDir::cleanPath(root).endsWith(QLatin1Char('/')) ? "" : "/");

    while (!stack.empty()) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.cancelled = true;
            return result;
        }
        const Pending dir = std::move(stack.back());
        stack.pop_back();

        std::error_code error;
        fs::directory_iterator it(dir.absolute, error);
        if (error) {
            if (dir.depth == 0)
                return result;
            result.unreadableDirs << dir.relative;
            continue;
        }
        if (dir.depth == 0)
            result.rootAccessible = true;

        const fs::directory_iterator end;
        while (it != end) {
            const fs::directory_entry &entry = *it;
            ++result.entriesSeen;
            bool valid = true;
            const QString name = fromNativeName(entry.path().filename(), valid);
            const QString relative = dir.relative.isEmpty() ? name : dir.relative + QLatin1Char('/') + name;

            // Lo que empieza por punto es del sistema o de otros programas (papeleras,
            // «._Título.epub» de macOS, control de versiones).
            if (!name.startsWith(QLatin1Char('.')) && !isSystemFolder(name)) {
                std::error_code statError;
                const fs::file_type own = entry.symlink_status(statError).type();
                // Se siguen los enlaces a ficheros, pero no los enlaces a carpetas, que
                // pueden formar ciclos.
                if (!statError && own == fs::file_type::directory) {
                    if (!valid)
                        result.invalidNames << relative;
                    else if (dir.depth < maxDepth)
                        stack.push_back({ entry.path(), relative, dir.depth + 1 });
                } else if (!statError && (own == fs::file_type::regular || own == fs::file_type::symlink)
                    && accept(name)) {
                    if (!valid) {
                        result.invalidNames << relative;
                    } else {
                        const QFileInfo info(prefix + relative);
                        if (info.isFile()) {
                            result.files.append({ relative, info.size(), info.lastModified().toMSecsSinceEpoch() });
                            if (progress && result.files.size() % 500 == 0)
                                progress(result.files.size());
                        }
                    }
                }
            }
            it.increment(error);
            if (error)
                break;
        }
        // Un error a media carpeta: lo visto vale, pero lo no visto no se sabe si está.
        if (error)
            result.unreadableDirs << dir.relative;
    }

    // Si la raíz ha dejado de estar mientras se recorría (un disco que se desconecta), lo
    // que falta no significa nada.
    if (!QFileInfo(root).isDir())
        result.rootAccessible = false;
    return result;
}

} // namespace libros
