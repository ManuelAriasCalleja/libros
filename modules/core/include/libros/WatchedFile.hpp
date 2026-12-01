// Un fichero que se acuerda de si ha fallado al leer. Los lectores toman un error por el final, y que
// falle el disco, o la red, no es que el libro esté estropeado.
#pragma once

#include <QFile>

namespace libros {

class WatchedFile : public QFile {
public:
    using QFile::QFile;
    bool failed = false;

protected:
    qint64 readData(char *data, qint64 size) override
    {
        const qint64 n = QFile::readData(data, size);
        failed = failed || n < 0;
        return n;
    }
};

} // namespace libros
