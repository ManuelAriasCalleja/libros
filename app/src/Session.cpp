#include "Session.hpp"

#include "MainWindow.hpp"

#include "libros/Backups.hpp"
#include "libros/Errors.hpp"

#include <QApplication>
#include <QTimer>

namespace libros {

int runSession(const Session &session)
{
    QString notice;
    for (;;) {
        QString backup;
        int code = 0;
        {
            covers::CoverLoader covers(session.cache, session.readers);
            Library library(session.catalog, session.readers);
            MainWindow window(library, covers, session.settings, session.opener);
            window.requestRestore = [&](const QString &path) {
                backup = path;
                window.close();
                QCoreApplication::exit(0);
            };
            if (session.prepare)
                session.prepare(window);
            window.show();
            window.start();
            if (!notice.isEmpty())
                QTimer::singleShot(0, &window, [&window, notice] { window.showError(notice); });
            code = QApplication::exec();
        }
        if (backup.isEmpty())
            return code;
        try {
            Backups(session.catalog).restore(backup);
            notice = QCoreApplication::translate("Session", "Se ha recuperado la copia de seguridad.");
        } catch (const Error &e) {
            notice = e.message();
        }
    }
}

} // namespace libros
