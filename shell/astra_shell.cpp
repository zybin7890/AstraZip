#include "astra_shell.h"
#ifdef Q_OS_WIN
// clang-format off
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <windows.h>
#include <shlobj.h>
#include <algorithm>
#include <optional>
// clang-format on

namespace
{
using Values          = QMap<QString, QString>;
using Maybe           = std::optional<QString>;
const QString classes = "Software\\Classes\\";
const QString ledger  = "Software\\AstraSuite\\ExplorerIntegration";

QString identify ( const QString& exe )
{
    const auto name = QFileInfo ( exe ).fileName ();
    for ( QString app : { QString ( "AstraZip" ), QString ( "AstraView" ) } )
        if ( !name.compare ( app + ".exe", Qt::CaseInsensitive ) )
            return app;
    throw QString ( "仅支持 AstraZip.exe 和 AstraView.exe。" );
}

Values plan ( const QString& app, const QString& exe )
{
    Values        values;
    const bool    zip                          = app == "AstraZip";
    const QString quoted                       = "\"" + QDir::toNativeSeparators ( exe ) + "\"";
    const QString icon                         = quoted + ",0";
    const QString input                        = " \"%1\"";
    const QString open                         = quoted + ( zip ? " --browse" : "" ) + input;
    const QString program                      = app + ( zip ? ".Archive" : ".Image" );
    const QString application                  = classes + "Applications\\" + app + ".exe";
    const QString type                         = classes + program;
    values[ type + "|" ]                       = zip ? "AstraZip 压缩文件" : "AstraView 图片";
    values[ application + "|FriendlyAppName" ] = app;
    for ( const auto& key : { type, application } )
    {
        values[ key + "\\DefaultIcon|" ]          = icon;
        values[ key + "\\shell\\open\\command|" ] = open;
    }
    auto verb = [ & ] ( const QString& target, const QString& id, const QString& label, const QString& cmd )
    {
        const auto key                      = classes + target + "\\shell\\" + app + "." + id;
        values[ key + "|MUIVerb" ]          = label;
        values[ key + "|Icon" ]             = icon;
        values[ key + "|MultiSelectModel" ] = "Single";
        values[ key + "\\command|" ]        = cmd;
    };
    if ( zip )
    {
        for ( const QString target : { QString ( "*" ), QString ( "Directory" ) } )
            verb ( target, "Pack", "用 AstraZip 压缩…", quoted + " --pack" + input );
    }
    const QString formats =
        zip ? "zip zipx 7z rar tar gz bz2 xz tgz txz tbz zst cab iso alz egg asar uue uu z01 cbz cbr cb7 cbt"
            : "bmp gif jpg jpeg jpe jfif png apng webp tif tiff ico svg avif avifs heic heif jxr wdp hdp dds bpg "
              "psd psb clip qoi jxl jp2 j2k jpc j2c pcx exr tga dng cr2 cr3 arw nef cbz cbr cb7 cbt";
    for ( auto ext : formats.split ( ' ' ) )
    {
        ext.prepend ( '.' );
        values[ application + "\\SupportedTypes|" + ext ]        = "";
        values[ classes + ext + "\\OpenWithProgids|" + program ] = "";
        const QString target                                     = "SystemFileAssociations\\" + ext;
        verb ( target, "Open", zip ? "用 AstraZip 打开" : "用 AstraView 查看图片", open );
        if ( zip )
        {
            // Resolve against the selected file, even in search results.
            verb ( target, "Here", "用 AstraZip 解压到当前文件夹", quoted + " --here" + input );
            verb ( target, "Named", "解压到同名文件夹", quoted + " --named" + input );
            verb ( target, "Smart", "用 AstraZip 智能解压", quoted + " --smart" + input );
        }
    }
    return values;
}

LPCWSTR wide ( const QString& s )
{
    return reinterpret_cast<LPCWSTR> ( s.utf16 () );
}
void check ( LSTATUS rc, const QString& key )
{
    if ( rc != ERROR_SUCCESS )
        throw QString ( "注册表操作失败 (%1)  %2" ).arg ( rc ).arg ( key );
}
struct Key
{
    HKEY handle = nullptr;
    ~Key ()
    {
        if ( handle )
            RegCloseKey ( handle );
    }
};
QString pathOf ( const QString& id )
{
    return id.section ( '|', 0, 0 );
}
QString nameOf ( const QString& id )
{
    return id.section ( '|', 1 );
}

// The root is injectable only inside this translation unit for isolated tests.
struct Registry
{
    HKEY  root;
    DWORD options = REG_OPTION_NON_VOLATILE;
#ifdef ASTRA_SHELL_TEST
    QString failWrite;
#endif
    bool open ( Key& key, const QString& path, REGSAM rights = KEY_READ ) const
    {
        auto rc = RegOpenKeyExW ( root, wide ( path ), 0, rights, &key.handle );
        if ( rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND )
            return false;
        check ( rc, path );
        return true;
    }
    Maybe read ( const QString& id ) const
    {
        Key key;
        if ( !open ( key, pathOf ( id ) ) )
            return {};
        DWORD      bytes = 0, kind = 0;
        const auto name = nameOf ( id );
        auto       rc   = RegQueryValueExW ( key.handle, wide ( name ), nullptr, &kind, nullptr, &bytes );
        if ( rc == ERROR_FILE_NOT_FOUND )
            return {};
        check ( rc, id );
        // An unrelated type must never compare equal to an owned string.
        if ( kind != REG_SZ || bytes < 2 || bytes % 2 )
            return QString ( QChar::Null );
        QString data ( bytes / 2, Qt::Uninitialized );
        check (
            RegQueryValueExW (
                key.handle,
                wide ( name ),
                nullptr,
                &kind,
                reinterpret_cast<BYTE*> ( data.data () ),
                &bytes
            ),
            id
        );
        if ( kind != REG_SZ || bytes != data.size () * 2 || !data.back ().isNull () )
            return QString ( QChar::Null );
        data.chop ( 1 );
        return data;
    }
    void write ( const QString& id, const Maybe& value, QSet<QString>& created ) const
    {
#ifdef ASTRA_SHELL_TEST
        if ( id == failWrite )
            throw QString ( "simulated write failure" );
#endif
        const auto path = pathOf ( id ), name = nameOf ( id );
        Key        key;
        if ( !value )
        {
            if ( open ( key, path, KEY_SET_VALUE ) )
                check ( RegDeleteValueW ( key.handle, wide ( name ) ), id );
            return;
        }
        if ( !open ( key, path, KEY_SET_VALUE ) )
        {
            QString part;
            for ( const auto& component : path.split ( '\\' ) )
            {
                if ( !part.isEmpty () )
                    part += '\\';
                part += component;
                Key child;
                if ( open ( child, part ) )
                    continue;
                DWORD disposition;
                check (
                    RegCreateKeyExW (
                        root,
                        wide ( part ),
                        0,
                        nullptr,
                        options,
                        KEY_WRITE,
                        nullptr,
                        &child.handle,
                        &disposition
                    ),
                    part
                );
                if ( disposition == REG_CREATED_NEW_KEY )
                    created.insert ( part );
            }
            if ( !open ( key, path, KEY_SET_VALUE ) )
                throw QString ( "注册表路径已变化" );
        }
        check (
            RegSetValueExW (
                key.handle,
                wide ( name ),
                0,
                REG_SZ,
                reinterpret_cast<const BYTE*> ( value->utf16 () ),
                ( value->size () + 1 ) * 2
            ),
            id
        );
    }
    void prune ( const QSet<QString>& created ) const
    {
        auto paths = created.values ();
        std::sort ( paths.begin (), paths.end (), std::greater<QString> () );
        for ( const auto& path : paths )
        {
            Key key;
            if ( !open ( key, path ) )
                continue;
            DWORD children = 0, count = 0;
            check (
                RegQueryInfoKeyW (
                    key.handle,
                    nullptr,
                    nullptr,
                    nullptr,
                    &children,
                    nullptr,
                    nullptr,
                    &count,
                    nullptr,
                    nullptr,
                    nullptr,
                    nullptr
                ),
                path
            );
            if ( !children && !count )
                check ( RegDeleteKeyW ( root, wide ( path ) ), path );
        }
    }
};

struct Registration
{
    Registry reg;
    QString  exe;
    QString  app    = identify ( exe );
    QString  record = ledger + "|" + app;
    Values   wanted = plan ( app, exe );

    Values previous ( QSet<QString>& keys ) const
    {
        const auto raw = reg.read ( record );
        if ( !raw )
            return {};
        const auto json   = QJsonDocument::fromJson ( raw->toUtf8 () ).object ();
        const auto oldExe = json[ "exe" ].toString ();
        if ( json[ "version" ].toInt () != 1 || identify ( oldExe ) != app )
            throw QString ( "无法识别旧注册记录，已保留原有设置。" );
        auto old = plan ( app, oldExe );
        for ( auto path : json[ "keys" ].toVariant ().toStringList () )
        {
            const auto it = old.lowerBound ( path );
            if ( path == ledger
                 || ( path.startsWith ( classes ) && it != old.end ()
                      && ( it.key ().startsWith ( path + "\\" ) || it.key ().startsWith ( path + "|" ) ) ) )
                keys.insert ( path );
        }
        return old;
    }
    bool active () const
    {
        QSet<QString> keys;
        if ( previous ( keys ) != wanted )
            return false;
        for ( auto [ id, value ] : wanted.asKeyValueRange () )
            if ( reg.read ( id ) != value )
                return false;
        return true;
    }
    bool ownsPath () const
    {
        const auto raw = reg.read ( record );
        if ( !raw )
            return false;
        const auto stored = QJsonDocument::fromJson ( raw->toUtf8 () ).object ().value ( "exe" ).toString ();
        return QDir::fromNativeSeparators ( stored ).compare ( QDir::fromNativeSeparators ( exe ), Qt::CaseInsensitive )
            == 0;
    }
    void update ( bool enable ) const
    {
        QSet<QString> keys;
        const auto    old = previous ( keys );
        if ( !enable && old.empty () )
            return;
        QMap<QString, Maybe> before, after;
        for ( auto [ id, value ] : old.asKeyValueRange () )
        {
            if ( ( !enable || !wanted.contains ( id ) ) && reg.read ( id ) == value )
            {
                before[ id ] = value;
                after[ id ]  = std::nullopt;
            }
        }
        if ( enable )
        {
            for ( auto [ id, value ] : wanted.asKeyValueRange () )
            {
                const auto current = reg.read ( id );
                if ( current && ( !old.contains ( id ) || *current != old.value ( id ) ) )
                    throw QString ( "已有其他注册项，已取消更改  " ) + id;
                if ( current != value )
                {
                    before[ id ] = current;
                    after[ id ]  = value;
                }
            }
        }
        QSet<QString> created;
        QStringList   written;
        try
        {
            for ( auto [ id, value ] : after.asKeyValueRange () )
            {
                reg.write ( id, value, created );
                written.prepend ( id );
            }
            if ( enable )
            {
                // Include the private ledger key in the same ownership list.
                Key key;
                if ( !reg.open ( key, ledger ) )
                    keys.insert ( ledger );
                keys.unite ( created );
                QJsonObject json{
                    { "version", 1 },
                    { "exe", exe },
                    { "keys", QJsonValue::fromVariant ( keys.values () ) }
                };
                reg.write (
                    record,
                    QString::fromUtf8 ( QJsonDocument ( json ).toJson ( QJsonDocument::Compact ) ),
                    created
                );
            }
            else
            {
                reg.prune ( keys - QSet<QString>{ ledger, "Software\\AstraSuite", "Software" } );
                reg.write ( record, {}, created );
            }
        }
        catch ( const QString& error )
        {
            QSet<QString> restored;
            for ( auto& id : written )
                if ( reg.read ( id ) == after[ id ] )
                    reg.write ( id, before[ id ], restored );
            reg.prune ( created );
            throw error;
        }
        if ( !enable && keys.contains ( ledger ) )
            reg.prune ( { ledger } );
    }
};
} // namespace
#endif

namespace AstraShell
{
bool removeIfOwned ()
{
#ifdef Q_OS_WIN
    try
    {
        Registration current{ { HKEY_CURRENT_USER }, QCoreApplication::applicationFilePath () };
        if ( current.ownsPath () )
            return setEnabled ( false );
    }
    catch ( const QString& )
    {
        return false;
    }
#endif
    return true;
}
bool enabled ()
{
#ifdef Q_OS_WIN
    try
    {
        return Registration{ { HKEY_CURRENT_USER }, QCoreApplication::applicationFilePath () }.active ();
    }
    catch ( const QString& )
    {
    }
#endif
    return false;
}
bool setEnabled ( bool enable, QString* error )
{
    if ( error )
        error->clear ();
#ifdef Q_OS_WIN
    try
    {
        Registration{ { HKEY_CURRENT_USER }, QCoreApplication::applicationFilePath () }.update ( enable );
        SHChangeNotify ( SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr );
        return true;
    }
    catch ( const QString& message )
    {
        if ( error )
            *error = message;
        return false;
    }
#else
    if ( enable && error )
        *error = "仅适用于 Windows。";
    return !enable;
#endif
}
} // namespace AstraShell
