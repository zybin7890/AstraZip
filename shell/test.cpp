// Standalone isolated test. NEVER touches real HKCU\Software\Classes or Bandizip/7-Zip associations.
#define ASTRA_SHELL_TEST
// clang-format off
#include "astra_shell.cpp"
#include <QCoreApplication>
#include <QDebug>
#include <QUuid>
#include <shellapi.h>
// clang-format on

#define VERIFY( expr )                                                                                                 \
    do                                                                                                                 \
    {                                                                                                                  \
        if ( !( expr ) )                                                                                               \
            throw QString ( "line %1: " #expr ).arg ( __LINE__ );                                                      \
    }                                                                                                                  \
    while ( false )

namespace
{
void assertKeyEmpty ( HKEY root, const QString& subPath )
{
    Key key;
    if ( RegOpenKeyExW ( root, wide ( subPath ), 0, KEY_READ, &key.handle ) == ERROR_FILE_NOT_FOUND )
        return;
    VERIFY ( key.handle != nullptr );
    DWORD children = 0;
    DWORD values   = 0;
    VERIFY (
        RegQueryInfoKeyW (
            key.handle,
            nullptr,
            nullptr,
            nullptr,
            &children,
            nullptr,
            nullptr,
            &values,
            nullptr,
            nullptr,
            nullptr,
            nullptr
        )
        == ERROR_SUCCESS
    );
    if ( children != 0 || values != 0 )
    {
        wchar_t name[ 512 ]{};
        DWORD   nameLen = 512;
        QString sample;
        if ( children
             && RegEnumKeyExW ( key.handle, 0, name, &nameLen, nullptr, nullptr, nullptr, nullptr ) == ERROR_SUCCESS )
            sample = "subkey=" + QString::fromWCharArray ( name, nameLen );
        else if (
            values
            && RegEnumValueW ( key.handle, 0, name, &nameLen, nullptr, nullptr, nullptr, nullptr ) == ERROR_SUCCESS
        )
            sample = "value=" + QString::fromWCharArray ( name, nameLen );
        throw QString ( "Key not empty: %1 children=%2 values=%3 %4" )
            .arg ( subPath )
            .arg ( children )
            .arg ( values )
            .arg ( sample );
    }
}

void verifyArgv ( const QString& cmdTemplate, const QString& expectedExe, const QString& expectedFlag )
{
    const QString sample = QStringLiteral ( "D:\\中文 目录\\图 片.zip" );
    QString       cmd    = cmdTemplate;
    cmd.replace ( "%1", sample );
    int   argc = 0;
    auto* argv = CommandLineToArgvW ( wide ( cmd ), &argc );
    VERIFY ( argv && argc == 3 );
    VERIFY ( QString::fromWCharArray ( argv[ 0 ] ) == expectedExe );
    VERIFY ( QString::fromWCharArray ( argv[ 1 ] ) == expectedFlag );
    VERIFY ( QString::fromWCharArray ( argv[ 2 ] ) == sample );
    LocalFree ( argv );
}
} // namespace

int main ()
{
    const DWORD pid     = GetCurrentProcessId ();
    const auto  sandbox = QStringLiteral ( "Software\\AstraZipShellTest_%1_%2" )
                              .arg ( pid )
                              .arg ( QUuid::createUuid ().toString ( QUuid::WithoutBraces ) );
    Key         sandboxKey;
    DWORD       disposition = 0;
    if ( RegCreateKeyExW (
             HKEY_CURRENT_USER,
             wide ( sandbox ),
             0,
             nullptr,
             REG_OPTION_VOLATILE,
             KEY_ALL_ACCESS,
             nullptr,
             &sandboxKey.handle,
             &disposition
         )
         || disposition != REG_CREATED_NEW_KEY )
        return 2;

    int result = 0;
    try
    {
        AstraShell::Options opts;
        opts.rootPrefix       = sandbox + "\\Classes";
        opts.ledgerPath       = sandbox + "\\Ledger";
        opts.contextMenu      = true;
        opts.fileAssociations = false;
        const QString classes = opts.rootPrefix + "\\";

        // 1. Pre-seed mock Bandizip & 7-Zip associations inside sandbox.
        Registry      reg{ HKEY_CURRENT_USER, REG_OPTION_VOLATILE, true };
        QSet<QString> seed;
        const QString zipDefault = classes + ".zip|";
        const QString s7zDefault = classes + ".7z|";
        const QString rarDefault = classes + ".rar|";
        reg.writeText ( zipDefault, "Bandizip.zip", seed );
        reg.write ( s7zDefault, RegValue{ REG_EXPAND_SZ, "7-Zip.7z" }, seed );
        reg.writeText ( classes + ".zip\\OpenWithProgids|Bandizip.zip", "", seed );
        reg.writeText (
            classes + "Bandizip.zip\\shell\\open\\command|",
            "\"C:\\Bandizip\\Bandizip.exe\" \"%1\"",
            seed
        );

        const QString exe    = QStringLiteral ( "C:/应用 程序/AstraZip.exe" );
        const QString moved  = QStringLiteral ( "D:/新 文件/AstraZip.exe" );
        const QString view   = QStringLiteral ( "C:/应用 程序/AstraView.exe" );
        const QString winExe = QStringLiteral ( "C:\\应用 程序\\AstraZip.exe" );

        // 2. Portable default: status is disabled, unregister is a clean no-op.
        auto st = AstraShell::status ( exe, opts );
        VERIFY ( !st.contextMenuEnabled && !st.fileAssociationsEnabled && !st.ownedByCurrentExe );
        QString err;
        VERIFY ( AstraShell::unregisterShell ( exe, opts, &err ) );
        VERIFY ( err.isEmpty () );

        // 3. Rollback on simulated write failure leaves zero AstraZip keys and preserves Bandizip/7-Zip.
        Registration failing{ reg, exe, opts };
        failing.reg.failWrite = failing.record;
        bool rolledBack       = false;
        try
        {
            failing.update ( true );
        }
        catch ( const QString& msg )
        {
            rolledBack = ( msg == "simulated write failure" );
        }
        VERIFY ( rolledBack );
        VERIFY ( !AstraShell::status ( exe, opts ).contextMenuEnabled );
        for ( const auto& id : failing.wanted.keys () )
            VERIFY ( !reg.read ( id ) );
        VERIFY ( reg.readText ( zipDefault ) == "Bandizip.zip" );
        VERIFY ( reg.read ( s7zDefault ) == ( RegValue{ REG_EXPAND_SZ, "7-Zip.7z" } ) );

        // 4. Context-menu-only registration via public API (idempotent).
        VERIFY ( AstraShell::registerShell ( exe, opts, &err ) );
        VERIFY ( err.isEmpty () );
        VERIFY ( AstraShell::registerShell ( exe, opts, &err ) );
        st = AstraShell::status ( exe, opts );
        VERIFY ( st.contextMenuEnabled && !st.fileAssociationsEnabled && st.ownedByCurrentExe );
        VERIFY ( reg.readText ( zipDefault ) == "Bandizip.zip" );
        VERIFY ( reg.read ( s7zDefault ) == ( RegValue{ REG_EXPAND_SZ, "7-Zip.7z" } ) );
        VERIFY ( !reg.read ( rarDefault ) );

        // Verify all 7 requested context menu verbs + open command & Unicode argv parsing.
        verifyArgv (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Smart\\command|" ).value_or ( "" ),
            winExe,
            "--smart"
        );
        verifyArgv (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Here\\command|" ).value_or ( "" ),
            winExe,
            "--here"
        );
        verifyArgv (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Named\\command|" ).value_or ( "" ),
            winExe,
            "--named"
        );
        verifyArgv (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Check\\command|" ).value_or ( "" ),
            winExe,
            "--check"
        );
        verifyArgv ( reg.readText ( classes + "*\\shell\\AstraZip.Pack\\command|" ).value_or ( "" ), winExe, "--pack" );
        verifyArgv (
            reg.readText ( classes + "Directory\\shell\\AstraZip.QuickZip\\command|" ).value_or ( "" ),
            winExe,
            "--quick-zip"
        );
        verifyArgv (
            reg.readText ( classes + "Directory\\shell\\AstraZip.Quick7z\\command|" ).value_or ( "" ),
            winExe,
            "--quick-7z"
        );
        VERIFY (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Smart|MUIVerb" ) == "智能解压"
        );
        VERIFY (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Here|MUIVerb" ) == "解压到此处"
        );
        VERIFY (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Named|MUIVerb" )
            == "解压到 \"文件名\\\""
        );
        VERIFY (
            reg.readText ( classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Check|MUIVerb" ) == "测试压缩文件"
        );
        VERIFY ( reg.readText ( classes + "*\\shell\\AstraZip.Pack|MUIVerb" ) == "添加到压缩文件..." );
        VERIFY ( reg.readText ( classes + "*\\shell\\AstraZip.QuickZip|MUIVerb" ) == "快速压缩为 ZIP" );
        VERIFY ( reg.readText ( classes + "*\\shell\\AstraZip.Quick7z|MUIVerb" ) == "快速压缩为 7Z" );

        // Verify key extensions including .zpaq, .zipx, .zst, .cbz, .iso.
        for (
            const QString ext :
            { "zip", "7z", "rar", "tar", "gz", "tgz", "bz2", "tbz", "xz", "txz", "zst", "zipx", "zpaq", "cbz", "iso" }
        )
        {
            const QString progId = "AstraZip.Archive." + ext;
            VERIFY ( reg.readText ( classes + "." + ext + "\\OpenWithProgids|" + progId ) == "" );
            VERIFY ( reg.readText ( classes + progId + "\\DefaultIcon|" ) == "\"" + winExe + "\",0" );
            VERIFY (
                reg.readText ( classes + progId + "\\shell\\open\\command|" ) == "\"" + winExe + "\" --browse \"%1\""
            );
        }

        // 5. Opt-in file associations with reversible backup/restore (Bandizip & 7-Zip preserved).
        AstraShell::Options assocOpts = opts;
        assocOpts.fileAssociations    = true;
        VERIFY ( AstraShell::registerShell ( exe, assocOpts, &err ) );
        st = AstraShell::status ( exe, assocOpts );
        VERIFY ( st.contextMenuEnabled && st.fileAssociationsEnabled && st.ownedByCurrentExe );
        VERIFY ( reg.readText ( zipDefault ) == "AstraZip.Archive.zip" );
        VERIFY ( reg.readText ( s7zDefault ) == "AstraZip.Archive.7z" );
        VERIFY ( reg.readText ( rarDefault ) == "AstraZip.Archive.rar" );

        // Re-registering after exe move preserves backed-up originals!
        VERIFY ( AstraShell::registerShell ( moved, assocOpts, &err ) );
        VERIFY ( AstraShell::status ( moved, assocOpts ).fileAssociationsEnabled );
        VERIFY ( !AstraShell::status ( exe, assocOpts ).ownedByCurrentExe );
        VERIFY ( AstraShell::removeIfOwned ( exe, assocOpts ) );
        VERIFY ( AstraShell::status ( moved, assocOpts ).contextMenuEnabled );

        // Conflict detection refuses to overwrite a user-customized verb.
        const auto hereCmd = classes + "SystemFileAssociations\\.zip\\shell\\AstraZip.Here\\command|";
        reg.writeText ( hereCmd, "custom", seed );
        VERIFY ( !AstraShell::status ( moved, assocOpts ).contextMenuEnabled );
        VERIFY ( !AstraShell::registerShell ( exe, assocOpts, &err ) );
        VERIFY ( !err.isEmpty () );

        // Simulate user switching .7z back to WinRAR before unregistering: must NOT overwrite user's newer choice.
        reg.writeText ( s7zDefault, "WinRAR.7z", seed );

        // Coexistence with AstraView in same sandbox.
        VERIFY ( AstraShell::registerShell ( view, opts, &err ) );
        VERIFY ( AstraShell::status ( view, opts ).contextMenuEnabled );

        // Unregister AstraZip: restores Bandizip on .zip, clears .rar, preserves WinRAR on .7z, leaves user "custom"
        // verb.
        VERIFY ( AstraShell::unregisterShell ( moved, assocOpts, &err ) );
        VERIFY ( reg.readText ( zipDefault ) == "Bandizip.zip" );
        VERIFY ( reg.readText ( s7zDefault ) == "WinRAR.7z" );
        VERIFY ( !reg.read ( rarDefault ) );
        VERIFY ( reg.readText ( hereCmd ) == "custom" );
        VERIFY ( !reg.read ( classes + ".zip\\OpenWithProgids|AstraZip.Archive.zip" ) );
        VERIFY ( reg.readText ( classes + ".zip\\OpenWithProgids|Bandizip.zip" ) == "" );
        VERIFY ( AstraShell::status ( view, opts ).contextMenuEnabled );

        // Unregister AstraView and verify zero AstraView leftovers.
        VERIFY ( AstraShell::unregisterShell ( view, opts, &err ) );
        Key probe;
        VERIFY ( !reg.open ( probe, classes + "Applications\\AstraView.exe" ) );
        VERIFY ( !reg.open ( probe, classes + ".png" ) );
        VERIFY ( !reg.open ( probe, classes + "Directory\\shell\\AstraView.Open" ) );

        // 6. Clean round-trip on a completely fresh sandbox subtree proves ZERO leftover keys/values.
        const QString       cleanBase = sandbox + "\\Clean";
        AstraShell::Options cleanOpts;
        cleanOpts.rootPrefix       = cleanBase + "\\Classes";
        cleanOpts.ledgerPath       = cleanBase + "\\Ledger";
        cleanOpts.contextMenu      = true;
        cleanOpts.fileAssociations = true;
        VERIFY ( AstraShell::registerShell ( exe, cleanOpts, &err ) );
        VERIFY ( AstraShell::status ( exe, cleanOpts ).fileAssociationsEnabled );
        VERIFY ( AstraShell::unregisterShell ( exe, cleanOpts, &err ) );
        VERIFY ( !AstraShell::status ( exe, cleanOpts ).contextMenuEnabled );
        assertKeyEmpty ( HKEY_CURRENT_USER, cleanOpts.rootPrefix );
        assertKeyEmpty ( HKEY_CURRENT_USER, cleanOpts.ledgerPath );

        // 7. V1 -> V2 migration & clean removal test.
        const QString       v1Base = sandbox + "\\V1";
        AstraShell::Options v1Opts;
        v1Opts.rootPrefix       = v1Base + "\\Classes";
        v1Opts.ledgerPath       = v1Base + "\\Ledger";
        v1Opts.contextMenu      = true;
        v1Opts.fileAssociations = false;
        QSet<QString> v1Created;
        const auto    v1Plan = planV1 ( "AstraZip", exe, v1Opts.rootPrefix + "\\" );
        for ( auto [ id, val ] : v1Plan.asKeyValueRange () )
            reg.writeText ( id, val, v1Created );
        v1Created.insert ( v1Opts.ledgerPath );
        QJsonObject v1Json{
            { "version", 1 },
            { "exe", exe },
            { "keys", QJsonValue::fromVariant ( v1Created.values () ) }
        };
        reg.writeText (
            v1Opts.ledgerPath + "|AstraZip",
            QString::fromUtf8 ( QJsonDocument ( v1Json ).toJson ( QJsonDocument::Compact ) ),
            v1Created
        );
        VERIFY ( AstraShell::status ( exe, v1Opts ).contextMenuEnabled );
        VERIFY ( AstraShell::unregisterShell ( exe, v1Opts, &err ) );
        assertKeyEmpty ( HKEY_CURRENT_USER, v1Opts.rootPrefix );
        assertKeyEmpty ( HKEY_CURRENT_USER, v1Opts.ledgerPath );

        qInfo () << "Isolated HKCU shell tests passed: rollback, 7 verbs, argv, associations backup/restore, move, "
                    "conflict, zero-leftover, v1 migration";
    }
    catch ( const QString& msg )
    {
        qCritical () << msg;
        result = 1;
    }

    if ( RegDeleteTreeW ( HKEY_CURRENT_USER, wide ( sandbox ) ) )
        return 3;
    return result;
}
