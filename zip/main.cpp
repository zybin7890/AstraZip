#include "cli.h"

#ifdef ASTRA_DEB_ENTRY
#include <cstdio>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <unistd.h>
#else
#include "../updates.h"
#include "window.h"
#ifdef ASTRA_HAS_SHELL
#include "astra_shell.h"
#endif
#include <QApplication>
#include <QTimer>
#endif
#ifdef Q_OS_WIN
// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on
#ifdef __MINGW32__
// An unmappable character may become '?' before main. Never expand it to files.
extern "C"
{
    int _dowildcard = 0;
}
#endif
#endif

static bool isCommand ( const QString& option )
{
    static const QStringList gui{
        "--",
        "--smart",
        "--pack",
        "--browse",
        "--choose",
        "--here",
        "--named",
        "--check",
        "--checksum",
        "--quick-zip",
        "--quick-7z"
    };
    return option.startsWith ( "--" ) && !gui.contains ( option );
}

int main ( int argc, char** argv )
{
    QCoreApplication::setOrganizationName ( "AstraSuite" );
    QCoreApplication::setApplicationName ( "AstraZip" );
    QCoreApplication::setApplicationVersion ( ASTRA_ZIP_VERSION );
    QStringList original;
#ifdef Q_OS_WIN
    // The CRT's narrow argv can contain extra wildcard matches. Rebuild the
    // complete Qt pointer table from the wide command line, including argv[0].
    auto wide = CommandLineToArgvW ( GetCommandLineW (), &argc );
    if ( !wide )
        return 2;
    QList<QByteArray> encoded;
    QList<char*>      pointers;
    encoded.reserve ( argc );
    pointers.reserve ( argc + 1 );
    for ( int i = 0; i < argc; ++i )
    {
        const auto text = QString::fromWCharArray ( wide[ i ] );
        if ( i )
            original.append ( text );
        encoded.append ( text.toLocal8Bit () );
        pointers.append ( encoded.last ().data () );
    }
    LocalFree ( wide );
    pointers.append ( nullptr );
    argv = pointers.data ();
#else
    for ( int i = 1; i < argc; ++i )
        original.append ( QString::fromLocal8Bit ( argv[ i ] ) );
#endif
    if ( isCommand ( original.value ( 0 ) ) )
    {
        // Keep archive member names out of Qt's own command-line parser.
        int              count     = 1;
        char*            program[] = { argv[ 0 ], nullptr };
        QCoreApplication app ( count, program );
#ifdef ASTRA_HAS_SHELL
        if ( original == QStringList{ "--remove-shell" } )
            return AstraShell::removeIfOwned () ? 0 : 1;
#endif
        return az::commandLine ( original );
    }
#ifdef ASTRA_DEB_ENTRY
    // Use the installed sibling, never PATH, cwd or an untrusted argv[0].
    // execv keeps the original PID, argument bytes and exit status.
    const auto self = QFile::symLinkTarget ( "/proc/self/exe" );
    if ( !self.isEmpty () )
    {
        const auto gui = QFile::encodeName ( QFileInfo ( self ).absolutePath () + "/astrazip-gui" );
        execv ( gui.constData (), argv );
    }
    std::fputs ( "AstraZip: cannot start the desktop executable.\n", stderr );
    return 2;
#else
    // Qt consumes options by compacting argv. Match the remaining pointers
    // back to their original Unicode text, and keep everything after -- literal.
    const int    split = int ( original.indexOf ( "--" ) );
    int          count = split < 0 ? argc : split + 1;
    QList<char*> qtArgs ( argv, argv + count );
    qtArgs.append ( nullptr );
    QApplication app ( count, qtArgs.data () );
#ifdef Q_OS_LINUX
    app.setDesktopFileName ( "astrazip" );
#endif
    QStringList args;
    for ( int i = 1, j = 1; i < count; ++i )
    {
        while ( j < argc && argv[ j ] != qtArgs.at ( i ) )
            ++j;
        if ( j == argc )
            return 2;
        args.append ( original.at ( j - 1 ) );
        ++j;
    }
    const bool command = isCommand ( args.value ( 0 ) );
    if ( split >= 0 )
    {
        if ( command )
            args.append ( "--" );
        for ( int i = split + 1; i < original.size (); ++i )
        {
            const auto& arg = original.at ( i );
            args.append ( args.isEmpty () && arg.startsWith ( "--" ) ? QFileInfo ( arg ).absoluteFilePath () : arg );
        }
    }
    if ( command )
        return az::commandLine ( args );
    QApplication::setWindowIcon ( QIcon ( ":/astra/app.png" ) );
    az::installStyle ();
    az::Window window;
    window.show ();
    AstraUpdates::onLaunch ( &window, az::Options::defaultPath () );
    QTimer::singleShot (
        0,
        &window,
        [ & ]
        {
            window.launch ( args );
        }
    );
    return app.exec ();
#endif
}
