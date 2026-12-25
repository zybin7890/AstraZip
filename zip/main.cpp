#include "cli.h"
#include "window.h"
#ifdef ASTRA_HAS_SHELL
#include "astra_shell.h"
#endif
#include <QApplication>
#include <QTimer>

int main(int argc,char **argv) {
    QCoreApplication::setOrganizationName("AstraSuite");
    QCoreApplication::setApplicationName("AstraZip");
    QCoreApplication::setApplicationVersion("1.1.0");
    const QByteArray first = argc>1 ? QByteArray(argv[1]) : QByteArray{};
    const QList<QByteArray> guiOptions{"--smart","--pack","--browse","--choose","--here","--named",
                                      "--check","--checksum","--quick-zip","--quick-7z"};
    if (first.startsWith("--") && !guiOptions.contains(first)) {
        QCoreApplication app(argc,argv);
#ifdef ASTRA_HAS_SHELL
        if (first == "--remove-shell") return AstraShell::removeIfOwned() ? 0 : 1;
#endif
        return az::commandLine(app.arguments().mid(1));
    }
    QApplication app(argc,argv);
    QApplication::setWindowIcon(QIcon(":/astra/app.png"));
    az::installStyle();
    az::Window window;
    window.show();
    QTimer::singleShot(0,&window,[&]{ window.launch(app.arguments().mid(1)); });
    return app.exec();
}
