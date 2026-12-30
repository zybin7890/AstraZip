#include "astra_shell.h"

#ifdef Q_OS_WIN
// clang-format off
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <optional>
#include <windows.h>
#include <shlobj.h>
// clang-format on

namespace
{
struct RegValue
{
    DWORD   type = REG_SZ;
    QString text;

    bool operator== ( const RegValue& other ) const = default;
};

using Values = QMap<QString, QString>;
using Maybe  = std::optional<RegValue>;

constexpr auto kDefaultClasses = "Software\\Classes";
constexpr auto kDefaultLedger  = "Software\\AstraSuite\\ExplorerIntegration";
constexpr auto kZipFormats     = "zip 7z rar tar gz tgz bz2 tbz tbz2 xz txz zst tzst zipx zpaq cbz cbr cb7 cbt "
                                 "cab iso alz egg asar uue uu z01 001 wim dmg lzh lzma jar";
constexpr auto kLegacyZipFormats =
    "zip zipx 7z rar tar gz bz2 xz tgz txz tbz zst cab iso alz egg asar uue uu z01 cbz cbr cb7 cbt";
constexpr auto kViewFormats =
    "bmp gif jpg jpeg jpe jfif png apng webp tif tiff ico svg avif avifs heic heif jxr wdp hdp dds bpg "
    "psd psb clip qoi jxl jp2 j2k jpc j2c pcx exr tga dng cr2 cr3 arw nef cbz cbr cb7 cbt";

struct BackupEntry
{
    bool    existed = false;
    DWORD   type    = REG_SZ;
    QString value;
};
using Backups = QMap<QString, BackupEntry>;

QString normalizePrefix ( QString path )
{
    path.replace ( '/', '\\' );
    while ( path.startsWith ( '\\' ) )
        path.remove ( 0, 1 );
    while ( path.endsWith ( '\\' ) )
        path.chop ( 1 );
    return path;
}

QString classesPrefix ( const AstraShell::Options& options )
{
    const auto normalized = normalizePrefix ( options.rootPrefix );
    if ( normalized.isEmpty () )
        throw QString ( "无效的注册表根路径。" );
    return normalized + '\\';
}

QString ledgerKey ( const AstraShell::Options& options )
{
    const auto normalized = normalizePrefix ( options.ledgerPath );
    if ( normalized.isEmpty () )
        throw QString ( "无效的注册表记录路径。" );
    return normalized;
}

bool isDefaultPrefix ( const AstraShell::Options& options )
{
    return normalizePrefix ( options.rootPrefix ).compare ( kDefaultClasses, Qt::CaseInsensitive ) == 0;
}

QString identify ( const QString& exe )
{
    const auto name = QFileInfo ( exe ).fileName ();
    for ( const QString app : { QStringLiteral ( "AstraZip" ), QStringLiteral ( "AstraView" ) } )
    {
        if ( name.compare ( app + ".exe", Qt::CaseInsensitive ) == 0 )
            return app;
    }
    throw QString ( "仅支持 AstraZip.exe 和 AstraView.exe。" );
}

QString progIdFor ( const QString& app, const QString& ext )
{
    if ( app == "AstraZip" )
        return QStringLiteral ( "AstraZip.Archive." ) + ext;
    return QStringLiteral ( "AstraView.Image" );
}

QStringList archiveExtensions ()
{
    return QString::fromLatin1 ( kZipFormats ).split ( ' ', Qt::SkipEmptyParts );
}

Values planV1 ( const QString& app, const QString& exe, const QString& classes )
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
        for ( const QString target : { QStringLiteral ( "*" ), QStringLiteral ( "Directory" ) } )
            verb ( target, "Pack", "用 AstraZip 压缩…", quoted + " --pack" + input );
    }
    const QString formats = zip ? QString::fromLatin1 ( kLegacyZipFormats ) : QString::fromLatin1 ( kViewFormats );
    for ( auto ext : formats.split ( ' ', Qt::SkipEmptyParts ) )
    {
        ext.prepend ( '.' );
        values[ application + "\\SupportedTypes|" + ext ]        = "";
        values[ classes + ext + "\\OpenWithProgids|" + program ] = "";
        const QString target                                     = "SystemFileAssociations\\" + ext;
        verb ( target, "Open", zip ? "用 AstraZip 打开" : "用 AstraView 查看图片", open );
        if ( zip )
        {
            verb ( target, "Here", "用 AstraZip 解压到当前文件夹", quoted + " --here" + input );
            verb ( target, "Named", "解压到同名文件夹", quoted + " --named" + input );
            verb ( target, "Smart", "用 AstraZip 智能解压", quoted + " --smart" + input );
        }
    }
    return values;
}

Values planV2 (
    const QString& app,
    const QString& exe,
    const QString& classes,
    bool           contextMenu,
    bool           fileAssociations
)
{
    Values values;
    if ( !contextMenu && !fileAssociations )
        return values;

    const bool    zip         = app == "AstraZip";
    const QString quoted      = "\"" + QDir::toNativeSeparators ( exe ) + "\"";
    const QString icon        = quoted + ",0";
    const QString input       = " \"%1\"";
    const QString open        = quoted + ( zip ? " --browse" : "" ) + input;
    const QString application = classes + "Applications\\" + app + ".exe";

    values[ application + "|FriendlyAppName" ]        = app;
    values[ application + "\\DefaultIcon|" ]          = icon;
    values[ application + "\\shell\\open\\command|" ] = open;

    auto verb = [ & ] ( const QString& target, const QString& id, const QString& label, const QString& cmd )
    {
        const auto key                      = classes + target + "\\shell\\" + app + "." + id;
        values[ key + "|MUIVerb" ]          = label;
        values[ key + "|Icon" ]             = icon;
        values[ key + "|MultiSelectModel" ] = "Single";
        values[ key + "\\command|" ]        = cmd;
    };

    if ( zip && contextMenu )
    {
        for ( const QString target : { QStringLiteral ( "*" ), QStringLiteral ( "Directory" ) } )
        {
            verb ( target, "Pack", QStringLiteral ( "添加到压缩文件..." ), quoted + " --pack" + input );
            verb ( target, "QuickZip", QStringLiteral ( "快速压缩为 ZIP" ), quoted + " --quick-zip" + input );
            verb ( target, "Quick7z", QStringLiteral ( "快速压缩为 7Z" ), quoted + " --quick-7z" + input );
        }
    }

    const QStringList formats =
        zip ? archiveExtensions () : QString::fromLatin1 ( kViewFormats ).split ( ' ', Qt::SkipEmptyParts );
    for ( const auto& rawExt : formats )
    {
        const QString dotExt  = "." + rawExt;
        const QString progId  = progIdFor ( app, rawExt );
        const QString typeKey = classes + progId;

        values[ application + "\\SupportedTypes|" + dotExt ]       = "";
        values[ classes + dotExt + "\\OpenWithProgids|" + progId ] = "";

        if ( zip || rawExt == formats.first () )
        {
            values[ typeKey + "|" ] = zip ? QStringLiteral ( "AstraZip %1 压缩文件" ).arg ( rawExt.toUpper () )
                                          : QStringLiteral ( "AstraView 图片" );
            values[ typeKey + "\\DefaultIcon|" ]          = icon;
            values[ typeKey + "\\shell\\open\\command|" ] = open;
        }

        if ( fileAssociations && zip )
            values[ classes + dotExt + "|" ] = progId;

        if ( contextMenu )
        {
            const QString target = "SystemFileAssociations\\" + dotExt;
            verb (
                target,
                "Open",
                zip ? QStringLiteral ( "用 AstraZip 打开" ) : QStringLiteral ( "用 AstraView 查看图片" ),
                open
            );
            if ( zip )
            {
                verb ( target, "Smart", QStringLiteral ( "智能解压" ), quoted + " --smart" + input );
                verb ( target, "Here", QStringLiteral ( "解压到此处" ), quoted + " --here" + input );
                verb ( target, "Named", QStringLiteral ( "解压到 \"文件名\\\"" ), quoted + " --named" + input );
                verb ( target, "Check", QStringLiteral ( "测试压缩文件" ), quoted + " --check" + input );
            }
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

bool planUsesKey ( const Values& values, const QString& path )
{
    const auto subPrefix = path + '\\';
    if ( const auto it = values.lowerBound ( subPrefix ); it != values.end () && it.key ().startsWith ( subPrefix ) )
        return true;
    const auto valPrefix = path + '|';
    if ( const auto it = values.lowerBound ( valPrefix ); it != values.end () && it.key ().startsWith ( valPrefix ) )
        return true;
    return false;
}

QSet<QString> protectedRootKeys ( const QString& classes, bool allowCustomPrune )
{
    QSet<QString> keep{
        QStringLiteral ( "Software" ),
        QStringLiteral ( "Software\\AstraSuite" ),
        normalizePrefix ( classes )
    };
    if ( !allowCustomPrune )
    {
        const QString base = normalizePrefix ( classes ) + '\\';
        keep.insert ( base + "Applications" );
        keep.insert ( base + "SystemFileAssociations" );
        keep.insert ( base + "*" );
        keep.insert ( base + "Directory" );
    }
    return keep;
}

// The root and options are injectable inside this translation unit for isolated tests.
struct Registry
{
    HKEY  root             = HKEY_CURRENT_USER;
    DWORD options          = REG_OPTION_NON_VOLATILE;
    bool  allowVolatileSub = false;
#ifdef ASTRA_SHELL_TEST
    QString failWrite;
#endif
    bool open ( Key& key, const QString& path, REGSAM rights = KEY_READ ) const
    {
        const auto rc = RegOpenKeyExW ( root, wide ( path ), 0, rights, &key.handle );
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
        const auto rc   = RegQueryValueExW ( key.handle, wide ( name ), nullptr, &kind, nullptr, &bytes );
        if ( rc == ERROR_FILE_NOT_FOUND )
            return {};
        check ( rc, id );
        if ( ( kind != REG_SZ && kind != REG_EXPAND_SZ ) || bytes < 2 || bytes % 2 )
            return RegValue{ kind, QString ( QChar::Null ) };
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
        if ( ( kind != REG_SZ && kind != REG_EXPAND_SZ ) || bytes != data.size () * 2 || !data.back ().isNull () )
            return RegValue{ kind, QString ( QChar::Null ) };
        data.chop ( 1 );
        return RegValue{ kind, data };
    }

    std::optional<QString> readText ( const QString& id ) const
    {
        const auto v = read ( id );
        if ( !v || v->type != REG_SZ )
            return {};
        return v->text;
    }

    void write ( const QString& id, const Maybe& value, QSet<QString>& created ) const
    {
#ifdef ASTRA_SHELL_TEST
        if ( id == failWrite )
            throw QString ( "simulated write failure" );
#endif
        const auto path = pathOf ( id );
        const auto name = nameOf ( id );
        Key        key;
        if ( !value )
        {
            if ( open ( key, path, KEY_SET_VALUE ) )
            {
                const auto rc = RegDeleteValueW ( key.handle, wide ( name ) );
                if ( rc != ERROR_FILE_NOT_FOUND )
                    check ( rc, id );
            }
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
                DWORD disposition = 0;
                auto  rc          = RegCreateKeyExW (
                    root,
                    wide ( part ),
                    0,
                    nullptr,
                    options,
                    KEY_WRITE,
                    nullptr,
                    &child.handle,
                    &disposition
                );
                if ( rc == ERROR_CHILD_MUST_BE_VOLATILE && allowVolatileSub )
                {
                    rc = RegCreateKeyExW (
                        root,
                        wide ( part ),
                        0,
                        nullptr,
                        REG_OPTION_VOLATILE,
                        KEY_WRITE,
                        nullptr,
                        &child.handle,
                        &disposition
                    );
                }
                check ( rc, part );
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
                value->type,
                reinterpret_cast<const BYTE*> ( value->text.utf16 () ),
                DWORD ( ( value->text.size () + 1 ) * sizeof ( wchar_t ) )
            ),
            id
        );
    }

    void writeText ( const QString& id, const QString& text, QSet<QString>& created ) const
    {
        write ( id, RegValue{ REG_SZ, text }, created );
    }

    void prune ( const QSet<QString>& created ) const
    {
        auto paths = created.values ();
        std::sort (
            paths.begin (),
            paths.end (),
            [] ( const QString& a, const QString& b )
            {
                const auto da = a.count ( '\\' );
                const auto db = b.count ( '\\' );
                if ( da != db )
                    return da > db;
                return a > b;
            }
        );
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
            {
                const auto rc = RegDeleteKeyW ( root, wide ( path ) );
                if ( rc != ERROR_FILE_NOT_FOUND )
                    check ( rc, path );
            }
        }
    }
};

struct PriorState
{
    int     version          = 0;
    bool    contextMenu      = false;
    bool    fileAssociations = false;
    QString exe;
    Values  values;
    Backups backups;
};

struct Registration
{
    Registry            reg;
    QString             exe;
    AstraShell::Options options;
    QString             classes = classesPrefix ( options );
    QString             ledger  = ledgerKey ( options );
    QString             app     = identify ( exe );
    QString             record  = ledger + "|" + app;
    Values              wanted  = planV2 ( app, exe, classes, options.contextMenu, options.fileAssociations );

    PriorState loadPrevious ( QSet<QString>& keys ) const
    {
        PriorState state;
        const auto raw = reg.read ( record );
        if ( !raw )
            return state;
        if ( raw->type != REG_SZ )
            throw QString ( "无法识别旧注册记录，已保留原有设置。" );
        const auto json = QJsonDocument::fromJson ( raw->text.toUtf8 () ).object ();
        state.version   = json[ "version" ].toInt ();
        state.exe       = json[ "exe" ].toString ();
        if ( ( state.version != 1 && state.version != 2 ) || identify ( state.exe ) != app )
            throw QString ( "无法识别旧注册记录，已保留原有设置。" );

        if ( state.version == 1 )
        {
            state.contextMenu      = true;
            state.fileAssociations = false;
            state.values           = planV1 ( app, state.exe, classes );
        }
        else
        {
            state.contextMenu      = json[ "contextMenu" ].toBool ( true );
            state.fileAssociations = json[ "fileAssociations" ].toBool ( false );
            state.values           = planV2 ( app, state.exe, classes, state.contextMenu, state.fileAssociations );
            const auto assocObj    = json[ "associations" ].toObject ();
            for ( auto it = assocObj.begin (); it != assocObj.end (); ++it )
            {
                const auto entry = it.value ().toObject ();
                state.backups.insert (
                    it.key (),
                    BackupEntry{
                        entry[ "existed" ].toBool ( false ),
                        DWORD ( entry[ "type" ].toInt ( int ( REG_SZ ) ) ),
                        entry[ "value" ].toString ()
                    }
                );
            }
        }

        const auto allowedLedger = ledger;
        for ( const auto& path : json[ "keys" ].toVariant ().toStringList () )
        {
            if ( path == allowedLedger || path.startsWith ( allowedLedger + "\\" ) )
            {
                keys.insert ( path );
                continue;
            }
            if ( path.startsWith ( classes ) && planUsesKey ( state.values, path ) )
                keys.insert ( path );
        }
        return state;
    }

    static bool isAssociationValueId ( const QString& id, const QString& classes )
    {
        if ( !id.startsWith ( classes + "." ) || !id.endsWith ( "|" ) )
            return false;
        const auto mid = id.mid ( classes.size () + 1, id.size () - classes.size () - 2 );
        return !mid.contains ( '\\' ) && !mid.isEmpty ();
    }

    bool matchesValues ( const Values& expected, bool associationOnly = false ) const
    {
        if ( expected.isEmpty () )
            return false;
        bool sawAny = false;
        for ( auto [ id, value ] : expected.asKeyValueRange () )
        {
            const bool isAssoc = isAssociationValueId ( id, classes );
            if ( associationOnly != isAssoc )
                continue;
            sawAny = true;
            if ( reg.readText ( id ) != value )
                return false;
        }
        return sawAny;
    }

    AstraShell::Status inspect () const
    {
        AstraShell::Status st;
        QSet<QString>      keys;
        const auto         prev = loadPrevious ( keys );
        if ( prev.version == 0 )
            return st;
        st.registeredExe = prev.exe;
        st.ownedByCurrentExe =
            QDir::fromNativeSeparators ( prev.exe ).compare ( QDir::fromNativeSeparators ( exe ), Qt::CaseInsensitive )
            == 0;
        if ( prev.contextMenu )
        {
            const auto ctxPlan =
                prev.version == 1 ? planV1 ( app, exe, classes ) : planV2 ( app, exe, classes, true, false );
            st.contextMenuEnabled = st.ownedByCurrentExe && matchesValues ( ctxPlan, false );
        }
        if ( prev.fileAssociations && app == "AstraZip" )
        {
            bool allMatched = true;
            for ( const auto& ext : archiveExtensions () )
            {
                const auto id     = classes + "." + ext + "|";
                const auto progId = progIdFor ( app, ext );
                if ( reg.readText ( id ) == progId )
                    st.associatedExtensions.append ( "." + ext );
                else
                    allMatched = false;
            }
            st.fileAssociationsEnabled = st.ownedByCurrentExe && allMatched && !st.associatedExtensions.isEmpty ();
        }
        return st;
    }

    bool ownsPath () const
    {
        const auto raw = reg.readText ( record );
        if ( !raw )
            return false;
        const auto stored = QJsonDocument::fromJson ( raw->toUtf8 () ).object ().value ( "exe" ).toString ();
        return QDir::fromNativeSeparators ( stored ).compare ( QDir::fromNativeSeparators ( exe ), Qt::CaseInsensitive )
            == 0;
    }

    void update ( bool enable ) const
    {
        if ( enable && !options.contextMenu && !options.fileAssociations )
            enable = false;

        QSet<QString> keys;
        const auto    prev = loadPrevious ( keys );
        if ( !enable && prev.version == 0 )
            return;

        const bool sameApp    = prev.version != 0;
        Backups    newBackups = prev.backups;

        QMap<QString, Maybe> before, after;
        QStringList          assocIdsRemoved;

        // Clean up values that belonged to the previous registration and are no longer wanted.
        for ( auto [ id, oldValue ] : prev.values.asKeyValueRange () )
        {
            const bool isAssoc = isAssociationValueId ( id, classes );
            if ( enable && wanted.contains ( id ) )
                continue;
            const auto current = reg.read ( id );
            if ( !current || current->type != REG_SZ || current->text != oldValue )
                continue;
            before[ id ] = current;
            if ( isAssoc )
            {
                const auto dotExt = id.mid ( classes.size (), id.size () - classes.size () - 1 );
                const auto bIt    = prev.backups.constFind ( dotExt );
                if ( bIt != prev.backups.constEnd () && bIt->existed )
                    after[ id ] = RegValue{ bIt->type, bIt->value };
                else
                    after[ id ] = std::nullopt;
                assocIdsRemoved.append ( dotExt );
            }
            else
            {
                after[ id ] = std::nullopt;
            }
        }

        if ( enable )
        {
            for ( auto [ id, targetValue ] : wanted.asKeyValueRange () )
            {
                const bool isAssoc = isAssociationValueId ( id, classes );
                const auto current = reg.read ( id );
                if ( isAssoc )
                {
                    const auto dotExt      = id.mid ( classes.size (), id.size () - classes.size () - 1 );
                    const bool ownedByPrev = sameApp && prev.values.contains ( id ) && current
                                          && current->type == REG_SZ && current->text == prev.values.value ( id );
                    if ( !ownedByPrev && !newBackups.contains ( dotExt ) )
                    {
                        if ( current )
                            newBackups.insert ( dotExt, BackupEntry{ true, current->type, current->text } );
                        else
                            newBackups.insert ( dotExt, BackupEntry{ false, REG_SZ, {} } );
                    }
                    if ( !current || current->type != REG_SZ || current->text != targetValue )
                    {
                        before[ id ] = current;
                        after[ id ]  = RegValue{ REG_SZ, targetValue };
                    }
                    continue;
                }

                // Non-association values must never clobber foreign/user-modified entries.
                if ( current
                     && ( !prev.values.contains ( id ) || current->type != REG_SZ
                          || current->text != prev.values.value ( id ) ) )
                    throw QString ( "已有其他注册项，已取消更改  " ) + id;
                if ( !current || current->type != REG_SZ || current->text != targetValue )
                {
                    before[ id ] = current;
                    after[ id ]  = RegValue{ REG_SZ, targetValue };
                }
            }
            if ( !options.fileAssociations )
            {
                for ( const auto& dotExt : assocIdsRemoved )
                    newBackups.remove ( dotExt );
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
                Key ledgerProbe;
                if ( !reg.open ( ledgerProbe, ledger ) )
                    keys.insert ( ledger );
                keys.unite ( created );

                // Prune any empty keys left over from removed v1/previous values.
                QSet<QString> removedKeys;
                for ( const auto& path : keys )
                {
                    if ( path == ledger || path.startsWith ( ledger + "\\" ) )
                        continue;
                    if ( !planUsesKey ( wanted, path ) )
                        removedKeys.insert ( path );
                }
                const auto protectedSet = protectedRootKeys ( classes, !isDefaultPrefix ( options ) );
                reg.prune ( removedKeys - protectedSet );
                keys.subtract ( removedKeys );

                QJsonObject assocJson;
                for ( auto it = newBackups.constBegin (); it != newBackups.constEnd (); ++it )
                {
                    assocJson.insert (
                        it.key (),
                        QJsonObject{ { "existed", it->existed }, { "type", int ( it->type ) }, { "value", it->value } }
                    );
                }

                QJsonObject json{
                    { "version", 2 },
                    { "exe", exe },
                    { "contextMenu", options.contextMenu },
                    { "fileAssociations", options.fileAssociations && app == "AstraZip" },
                    { "keys", QJsonValue::fromVariant ( keys.values () ) },
                    { "associations", assocJson }
                };
                reg.writeText (
                    record,
                    QString::fromUtf8 ( QJsonDocument ( json ).toJson ( QJsonDocument::Compact ) ),
                    created
                );
            }
            else
            {
                const auto protectedSet = protectedRootKeys ( classes, !isDefaultPrefix ( options ) );
                reg.prune ( keys - protectedSet );
                reg.write ( record, {}, created );
                if ( keys.contains ( ledger ) )
                    reg.prune ( { ledger } );
            }
        }
        catch ( const QString& error )
        {
            QSet<QString> restored;
            for ( const auto& id : written )
            {
                if ( reg.read ( id ) == after[ id ] )
                    reg.write ( id, before[ id ], restored );
            }
            reg.prune ( created );
            throw error;
        }
    }
};

AstraShell::Options defaultOptions ()
{
    return AstraShell::Options{};
}

QString resolveExe ( const QString& exePath )
{
    return exePath.isEmpty () ? QCoreApplication::applicationFilePath () : exePath;
}

Registry makeRegistry ( const AstraShell::Options& options )
{
    Registry reg;
    reg.root             = HKEY_CURRENT_USER;
    reg.options          = REG_OPTION_NON_VOLATILE;
    reg.allowVolatileSub = !isDefaultPrefix ( options );
    return reg;
}
} // namespace
#endif

namespace AstraShell
{
QStringList supportedArchiveExtensions ()
{
#ifdef Q_OS_WIN
    return archiveExtensions ();
#else
    return QString::fromLatin1 ( kZipFormats ).split ( ' ', Qt::SkipEmptyParts );
#endif
}

Status status ( const QString& exePath, const Options& options )
{
#ifdef Q_OS_WIN
    try
    {
        return Registration{ makeRegistry ( options ), resolveExe ( exePath ), options }.inspect ();
    }
    catch ( const QString& )
    {
    }
#else
    Q_UNUSED ( exePath );
    Q_UNUSED ( options );
#endif
    return Status{};
}

bool registerShell ( const QString& exePath, const Options& options, QString* error )
{
    if ( error )
        error->clear ();
#ifdef Q_OS_WIN
    try
    {
        Registration{ makeRegistry ( options ), resolveExe ( exePath ), options }.update ( true );
        if ( isDefaultPrefix ( options ) )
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
    Q_UNUSED ( exePath );
    Q_UNUSED ( options );
    if ( error )
        *error = "仅适用于 Windows。";
    return false;
#endif
}

bool unregisterShell ( const QString& exePath, const Options& options, QString* error )
{
    if ( error )
        error->clear ();
#ifdef Q_OS_WIN
    try
    {
        Registration{ makeRegistry ( options ), resolveExe ( exePath ), options }.update ( false );
        if ( isDefaultPrefix ( options ) )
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
    Q_UNUSED ( exePath );
    Q_UNUSED ( options );
    return true;
#endif
}

bool removeIfOwned ( const QString& exePath, const Options& options )
{
#ifdef Q_OS_WIN
    try
    {
        Registration current{ makeRegistry ( options ), resolveExe ( exePath ), options };
        if ( current.ownsPath () )
            return unregisterShell ( exePath, options );
    }
    catch ( const QString& )
    {
        return false;
    }
#else
    Q_UNUSED ( exePath );
    Q_UNUSED ( options );
#endif
    return true;
}

bool removeIfOwned ()
{
    return removeIfOwned ( {}, defaultOptions () );
}

bool enabled ()
{
#ifdef Q_OS_WIN
    const auto st = status ( {}, defaultOptions () );
    return st.contextMenuEnabled;
#else
    return false;
#endif
}

bool setEnabled ( bool enable, QString* error )
{
    if ( enable )
        return registerShell ( {}, defaultOptions (), error );
    return unregisterShell ( {}, defaultOptions (), error );
}
} // namespace AstraShell
