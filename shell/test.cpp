// Standalone only. Never call the public API against the desktop.
#define ASTRA_SHELL_TEST
// clang-format off
#include "astra_shell.cpp"
#include <shellapi.h>
#include <QUuid>
#include <QDebug>
// clang-format on
#define VERIFY( expr )                                                                                                 \
    do                                                                                                                 \
    {                                                                                                                  \
        if ( !( expr ) )                                                                                               \
            throw QString ( "line %1: " #expr ).arg ( __LINE__ );                                                      \
    }                                                                                                                  \
    while ( false )

int main ()
{
    const auto path = "Software\\AstraShellTest-" + QUuid::createUuid ().toString ( QUuid::WithoutBraces );
    Key        root;
    DWORD      disposition;
    if ( RegCreateKeyExW (
             HKEY_CURRENT_USER,
             wide ( path ),
             0,
             nullptr,
             REG_OPTION_VOLATILE,
             KEY_ALL_ACCESS,
             nullptr,
             &root.handle,
             &disposition
         )
         || disposition != REG_CREATED_NEW_KEY )
        return 2;
    int result = 0;
    try
    {
        Registry      reg{ root.handle, REG_OPTION_VOLATILE };
        Registration  zip{ reg, "C:/应用 程序/AstraZip.exe" };
        Registration  moved{ reg, "D:/新 文件/AstraZip.exe" };
        Registration  view{ reg, "C:/应用 程序/AstraView.exe" };
        QSet<QString> seed;
        const QString defaultId = classes + ".zip|";
        reg.write ( defaultId, "Existing", seed );
        VERIFY ( !zip.active () && !view.active () );
        zip.update ( false );
        Registration failed  = zip;
        failed.reg.failWrite = failed.record;
        bool rolledBack      = false;
        try
        {
            failed.update ( true );
        }
        catch ( const QString& msg )
        {
            rolledBack = msg == "simulated write failure";
        }
        VERIFY ( rolledBack && !zip.active () );
        for ( auto id : zip.wanted.keys () )
            VERIFY ( !reg.read ( id ) );
        VERIFY ( reg.read ( defaultId ) == "Existing" );
        zip.update ( true );
        zip.update ( true );
        view.update ( true );
        VERIFY ( zip.active () && view.active () && !moved.active () );
        VERIFY ( reg.read ( defaultId ) == "Existing" );
        const auto here = classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Here\\command|";
        const auto cmd  = reg.read ( here ).value_or ( "" ).replace ( "%1", "D:\\中文 目录\\图 片.zip" );
        int        argc;
        auto       argv = CommandLineToArgvW ( wide ( cmd ), &argc );
        VERIFY ( argv && argc == 3 );
        VERIFY ( QString::fromWCharArray ( argv[ 0 ] ) == "C:\\应用 程序\\AstraZip.exe" );
        VERIFY ( QString::fromWCharArray ( argv[ 1 ] ) == "--here" );
        VERIFY ( QString::fromWCharArray ( argv[ 2 ] ) == "D:\\中文 目录\\图 片.zip" );
        LocalFree ( argv );
        moved.update ( true );
        VERIFY ( moved.active () && !zip.active () );
        VERIFY ( moved.ownsPath () && !zip.ownsPath () );
        reg.write ( here, "custom", seed );
        VERIFY ( !moved.active () );
        bool conflict = false;
        try
        {
            zip.update ( true );
        }
        catch ( const QString& )
        {
            conflict = true;
        }
        VERIFY ( conflict );
        moved.update ( false );
        VERIFY ( reg.read ( here ) == "custom" && reg.read ( defaultId ) == "Existing" );
        VERIFY ( !reg.read ( classes + ".zip\\OpenWithProgids|AstraZip.Archive" ) );
        VERIFY ( view.active () );
        view.update ( false );
        VERIFY ( !view.active () );
        Key key;
        VERIFY ( !reg.open ( key, classes + "Applications\\AstraView.exe" ) );
        VERIFY ( !reg.open ( key, classes + ".png" ) );
        VERIFY ( !reg.open ( key, classes + "Directory" ) );
        qInfo () << "Isolated registry, argv, move, conflict and removal passed";
    }
    catch ( const QString& msg )
    {
        qCritical () << msg;
        result = 1;
    }
    if ( RegDeleteTreeW ( HKEY_CURRENT_USER, wide ( path ) ) )
        return 3;
    return result;
}
