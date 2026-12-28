#include "Inside.hpp"

#include "libros/DirectoryWalker.hpp"

#include <QDir>
#include <QFileInfo>

namespace libros {

bool isInside(const QString &path, const QString &folder)
{
    const QString root = folder.endsWith(QLatin1Char('/')) ? folder : folder + QLatin1Char('/');
    return path.compare(folder, pathCase) == 0 || path.startsWith(root, pathCase);
}

bool isSameOrInside(const QString &folder, const QString &root)
{
    const FolderIdentity wanted = folderIdentity(root);
    if (wanted == FolderIdentity())
        return false;
    for (QString at = folder;;) {
        if (folderIdentity(at) == wanted)
            return true;
        const QString parent = QFileInfo(at).path();
        if (parent == at || parent.isEmpty())
            return false;
        at = parent;
    }
}

std::optional<Collection> collectionAt(Store &store, const QString &real)
{
    const QList<Collection> collections = store.collections();
    for (const Collection &c : collections) {
        const QString root = QFileInfo(c.root).canonicalFilePath();
        if (isInside(real, QDir::cleanPath(c.root))
            || (!root.isEmpty() && (isInside(real, root) || isSameOrInside(real, root))))
            return c;
    }
    return std::nullopt;
}

} // namespace libros
