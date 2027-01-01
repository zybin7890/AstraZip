#include "archive.h"

#include "adaptive.h"
#include "safety.h"
#include "iso_writer.h"
#include "seven_blocks.h"
#include "tar_links.h"
#include "worker_cpu.h"
#include "xz_reader.h"
#include "xz_writer.h"
#include "zip_writer.h"
#include "zipx_names.h"
#include "zipx_parts.h"

#include <algorithm>
#include <bit>
#include <filesystem>
#include <libdeflate.h>
#include <limits>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QtEndian>
#include <QThread>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace az
{
namespace
{
const QStringList extensions{
    "zip",
    "7z",
    "rar",
    "alz",
    "egg",
    "zipx",
    "tar",
    "gz",
    "tgz",
    "bz2",
    "tbz",
    "tbz2",
    "xz",
    "txz",
    "zst",
    "tzst",
    "lzma",
    "lzh",
    "arj",
    "cab",
    "001",
    "z01",
    "iso",
    "udf",
    "wim",
    "esd",
    "dmg",
    "vhd",
    "vhdx",
    "vdi",
    "jar",
    "apk",
    "epub",
    "cbz",
    "cbr",
    "deb",
    "rpm",
    "xar",
    "cpio",
    "ar",
    "asar",
    "uue",
    "uu",
    "zpaq"
};
QString fullPath ( const QString& s )
{
    return QDir::cleanPath ( QFileInfo ( s ).absoluteFilePath () );
}
bool equivalent ( const QString& a, const QString& b )
{
#ifdef Q_OS_WIN
    return a.compare ( b, Qt::CaseInsensitive ) == 0;
#else
    return a == b;
#endif
}
void publish ( const QString& src, const QString& dst, bool replace )
{
    const QFileInfo old ( dst );
    if ( detail::linked ( old ) || ( old.exists () && !old.isFile () ) )
        throw Error{ "无法替换此位置。", dst };
    if ( !replace )
    {
        if ( !QFile::rename ( src, dst ) )
            throw Error{ "目标已存在或不可写。", dst };
        return;
    }
    std::error_code err;
    std::filesystem::rename ( QFileInfo ( src ).filesystemFilePath (), old.filesystemFilePath (), err );
    if ( err )
        throw Error{ "无法保存压缩包，原文件已保留。", dst + "\n" + QString::fromStdString ( err.message () ) };
}

QString asPath ( QString path, bool folder )
{
    path.replace ( '\\', '/' );
    while ( path.startsWith ( "./" ) )
        path.remove ( 0, 2 );
    if ( folder && path.endsWith ( '/' ) )
        path.chop ( 1 );
    return path;
}
} // namespace

bool validPath ( const QString& path )
{
    const QByteArray utf = path.toUtf8 ();
    return path.size () < 32760 && path.count ( '/' ) < 256 && az_relative_name ( utf.data (), size_t ( utf.size () ) );
}
QString scratchTemplate ( const QString& root )
{
    // Keep staging and rollback on the destination volume. Only working
    // copies and decoder scratch files use the optional temporary directory.
    return QDir ( root.isEmpty () ? QDir::tempPath () : root ).filePath ( "AstraZip-XXXXXX" );
}
QString formatSize ( qint64 n )
{
    if ( n < 0 )
        return QStringLiteral ( "—" );
    return QLocale::c ().formattedDataSize ( n, 2, QLocale::DataSizeTraditionalFormat );
}
QStringList packFormats ()
{
    QStringList result{
        "zip",
        "7z",
        "zipx",
#ifdef Q_OS_WIN
        "exe",
#endif
        "tar",
        "tgz",
        "gz",
        "xz",
        "zpaq",
        "tbz",
        "txz",
        "tar.gz",
        "tar.xz",
        "tar.bz2",
        "bz2",
        "iso"
    };
    return result;
}
QString canonicalFormat ( const QString& suffix )
{
    if ( suffix == "exe" )
        return "7z";
    if ( suffix == "zipx" )
        return "zip";
    if ( suffix == "tgz" )
        return "tar.gz";
    if ( suffix == "tbz" )
        return "tar.bz2";
    if ( suffix == "txz" )
        return "tar.xz";
    if ( suffix == "gz" )
        return "gzip";
    if ( suffix == "bz2" )
        return "bzip2";
    return suffix;
}
bool rawStream ( const QString& suffix )
{
    const auto format = canonicalFormat ( suffix );
    return format == "gzip" || format == "bzip2" || format == "xz";
}
QString archiveFilter ()
{
    return "压缩文件 (*." + extensions.join ( " *." ) + ");;自解压文件 (*.exe);;所有文件 (*)";
}
bool supportsZipCodepage ( const QString& name )
{
    return name.endsWith ( ".zip", Qt::CaseInsensitive ) || name.endsWith ( ".zipx", Qt::CaseInsensitive )
        || name.endsWith ( ".zipx.001", Qt::CaseInsensitive ) || name.endsWith ( ".z01", Qt::CaseInsensitive );
}
bool looksLikeArchive ( const QString& name )
{
    const QFileInfo info ( name );
    const auto      ext = info.suffix ().toLower ();
    if ( ext != "exe" || !info.isAbsolute () )
        return extensions.contains ( ext );
    // Dropping a normal executable must still offer to compress it. Check the
    // 7z start header and its CRC before treating an EXE as an archive.
    QFile file ( name );
    if ( !file.open ( QIODevice::ReadOnly ) || file.read ( 2 ) != "MZ" )
        return false;
    const auto        bytes     = file.read ( 1024 * 1024 );
    static const auto signature = QByteArray::fromHex ( "377abcaf271c" );
    qsizetype         pos       = 0;
    while ( ( pos = bytes.indexOf ( signature, pos ) ) >= 0 && pos + 32 <= bytes.size () )
    {
        const auto* header = bytes.constData () + pos;
        if ( header[ 6 ] == 0 && qFromLittleEndian<quint32> ( header + 8 ) == libdeflate_crc32 ( 0, header + 12, 20 ) )
        {
            const auto available = quint64 ( file.size () - 2 - pos - 32 );
            const auto offset    = qFromLittleEndian<quint64> ( header + 12 );
            if ( offset <= available && qFromLittleEndian<quint64> ( header + 20 ) <= available - offset )
                return true;
        }
        pos += signature.size ();
    }
    return false;
}
QStringList compactSelection ( QStringList input )
{
    QSet<QString> all ( input.cbegin (), input.cend () );
    QStringList   list;
    list.reserve ( all.size () );
    for ( const QString& name : std::as_const ( all ) )
    {
        bool contained = false;
        for ( auto slash = name.indexOf ( '/' ); slash >= 0; slash = name.indexOf ( '/', slash + 1 ) )
        {
            if ( all.contains ( name.left ( slash ) ) )
            {
                contained = true;
                break;
            }
        }
        if ( !contained )
            list << name;
    }
    return list;
}
QString Archive::name () const
{
    return QFileInfo ( path ).fileName ();
}
QString Archive::stem () const
{
    QString result = name ();
    if ( result.endsWith ( ".001" ) )
        result.chop ( 4 );
    result = QFileInfo ( result ).completeBaseName ();
    if ( result.endsWith ( ".tar", Qt::CaseInsensitive ) )
        result.chop ( 4 );
    return validPath ( result ) ? result : QStringLiteral ( "解压文件" );
}
namespace
{
bool standalone ( const Archive& a )
{
    return !a.encrypted && !a.codepage && !a.cache && a.inner.isEmpty () && a.volumes == 1
        && !a.path.endsWith ( ".001" );
}

// 7-Zip reports ZIP LZMA as LZMA:eos. Only pass known encoder names.
QString zipxEncoder ( const Entry& item )
{
    const auto method = item.method.section ( ' ', -1 ).section ( ':', 0, 0 );
    if ( method == "Store" )
        return "Copy";
    for ( const auto* name : { "LZMA", "XZ", "Deflate", "Deflate64", "BZip2", "PPMd" } )
        if ( method.compare ( QLatin1String ( name ), Qt::CaseInsensitive ) == 0 )
            return QLatin1String ( name );
    return {};
}
QString zipxCipher ( const Entry& item )
{
    if ( !item.encrypted )
        return {};
    auto name = item.method.section ( ' ', 0, 0 );
    if ( name == "ZipCrypto" )
        return name;
    if ( name == "AES-256" || name == "AES-192" || name == "AES-128" )
        return name.remove ( '-' );
    throw Error{ "不能确认该条目的加密方式，未修改原包。", item.path };
}

QString additionCipher ( const Archive& a )
{
    QString result;
    for ( const auto& item : a.entries )
    {
        if ( !item.encrypted )
            continue;
        const auto cipher = zipxCipher ( item );
        if ( !result.isEmpty () && result != cipher )
            return "AES256";
        result = cipher;
    }
    return result;
}

void verifyZipx (
    const Archive&                before,
    const Archive&                after,
    const Edit&                   op,
    const QString&                member,
    const QHash<QString, qint64>& additions,
    const QString&                cipher
)
{
    if ( after.format != "zip" || ( op.mode != Edit::Comment && after.comment != before.comment ) )
        throw Error{ "ZIPX 格式或注释发生变化，已保留原文件。" };
    const auto sameMethod = [ & ] ( const Entry& old, const Entry& saved )
    {
        if ( old.method == saved.method )
            return true;
        // 7-Zip appends a version to some unencrypted entries (Store:v1).
        // The native directory reader exposes only the ZIP method number.
        if ( before.nativeZip == after.nativeZip || old.encrypted || saved.encrypted )
            return false;
        const auto& native = before.nativeZip ? old.method : saved.method;
        const auto& codec  = before.nativeZip ? saved.method : old.method;
        return ( native == "Store" || native == "Deflate" ) && codec.startsWith ( native + ':' );
    };
    QSet<QString> removed;
    if ( op.mode == Edit::Delete )
    {
        removed = QSet<QString> ( op.paths.cbegin (), op.paths.cend () );
        for ( const auto& path : std::as_const ( removed ) )
            if ( after.index.contains ( path ) )
                throw Error{ "ZIPX 中的项目未删除，已保留原文件。", path };
    }
    if ( op.mode == Edit::Folder && !after.entry ( op.target ).folder )
        throw Error{ "ZIPX 未能创建文件夹，已保留原文件。", op.target };
    const bool rename = op.mode == Edit::Rename;
    const auto from   = rename ? op.paths.first () : QString ();
    if ( rename
         && ( after.index.contains ( from ) || after.entry ( op.target ).folder != before.entry ( from ).folder ) )
        throw Error{ "ZIPX 重命名校验失败，已保留原文件。", from };
    int files = 0;
    for ( const auto& old : before.entries )
    {
        if ( old.synthetic )
            continue;
        if ( !removed.isEmpty () )
        {
            bool deleted = removed.contains ( old.path );
            for ( auto i = old.path.indexOf ( '/' ); !deleted && i >= 0; i = old.path.indexOf ( '/', i + 1 ) )
                deleted = removed.contains ( old.path.left ( i ) );
            if ( deleted )
                continue;
        }
        if ( !old.folder )
            ++files;
        const auto  dest  = rename && ( old.path == from || old.path.startsWith ( from + '/' ) )
                              ? op.target + old.path.mid ( from.size () )
                              : old.path;
        const auto& saved = after.entry ( dest );
        if ( old.path == member )
        {
            if ( saved.folder || saved.size != QFileInfo ( op.paths.first () ).size () || zipxCipher ( saved ) != cipher
                 || ( zipxEncoder ( saved ) != zipxEncoder ( old ) && zipxEncoder ( saved ) != "Copy" ) )
                throw Error{ "ZIPX 回写校验失败，已保留原文件。", member };
        }
        else if (
            saved.synthetic || saved.folder != old.folder
            || ( !old.folder
                 && ( saved.size != old.size || saved.packed != old.packed || saved.crc != old.crc
                      || !sameMethod ( old, saved ) || saved.encrypted != old.encrypted ) )
        )
            throw Error{ "ZIPX 中的其他条目发生变化，已保留原文件。", old.path };
    }
    const auto prefix = op.target.isEmpty () ? QString () : op.target + '/';
    for ( auto i = additions.cbegin (); i != additions.cend (); ++i )
    {
        const auto& saved = after.entry ( prefix + i.key () );
        if ( saved.folder != ( i.value () < 0 )
             || ( !saved.folder && ( saved.size != i.value () || zipxCipher ( saved ) != cipher ) ) )
            throw Error{ "ZIPX 新增条目校验失败，已保留原文件。", saved.path };
        if ( !saved.folder )
            ++files;
    }
    if ( files != after.files )
        throw Error{ "ZIPX 文件数量不符，已保留原文件。" };
}
} // namespace
bool Archive::zipx () const
{
    return format == "zip"
        && ( path.endsWith ( ".zipx", Qt::CaseInsensitive ) || path.endsWith ( ".zipx.001", Qt::CaseInsensitive ) );
}
bool Archive::canUpdateDocument ( const Entry& item ) const
{
    return !item.folder && !item.link && editable () && ( !zipx () || !zipxEncoder ( item ).isEmpty () );
}
bool Archive::editable () const
{
    if ( zipx () )
    {
        if ( cache || !inner.isEmpty () || readCodepage () )
            return false;
        if ( zipxParts )
            return zipxParts->writable ();
        if ( volumes != 1 || path.endsWith ( ".001" ) )
            return false;
        const QFileInfo file ( path );
        return file.isFile () && file.isWritable () && !detail::linked ( file );
    }
    return standalone ( *this )
        && ( ( format == "zip" && path.endsWith ( ".zip", Qt::CaseInsensitive ) )
             || ( format == "7z" && path.endsWith ( ".7z", Qt::CaseInsensitive ) )
             || ( format == "tar" && !tarHardLinks && path.endsWith ( ".tar", Qt::CaseInsensitive ) ) );
}
QString Archive::extractTo ( bool smart, bool folderForSingleFile ) const
{
    const QDir dir  = QFileInfo ( path ).dir ();
    const auto root = children.constFind ( QString () );
    if ( smart && root != children.cend () && root->size () == 1
         && ( entries.at ( root->front () ).folder || !folderForSingleFile ) )
        return dir.absolutePath ();
    return dir.absoluteFilePath ( stem () );
}
const Entry& Archive::entry ( const QString& name ) const
{
    const auto it = index.constFind ( name );
    if ( it == index.cend () )
        throw Error{ "找不到压缩包内的项目。", name };
    return entries.at ( *it );
}

namespace detail
{
bool linked ( const QFileInfo& file )
{
    return file.isSymbolicLink () || file.isJunction ();
}
void ensureDirectory ( const QString& path )
{
    const auto clean = fullPath ( path );
    QString    dir   = clean;
    while ( !dir.isEmpty () )
    {
        const QFileInfo file ( dir );
        if ( linked ( file ) || ( file.exists () && !file.isDir () ) )
            throw Error{ "目标路径经过链接或同名文件，无法安全写入。", dir };
        auto parent = file.absolutePath ();
        if ( parent == dir )
            break;
        dir = parent;
    }
    if ( !QDir ().mkpath ( clean ) )
        throw Error{ "无法创建目标文件夹。", clean };
}
// Only external consumers need a file path.
QString externalSource ( const Archive& a, std::unique_ptr<QTemporaryDir>& scratch, const QString& root )
{
    if ( a.tarData.isNull () )
        return a.source ();
    scratch = std::make_unique<QTemporaryDir> ( scratchTemplate ( root ) );
    if ( !scratch->isValid () )
        throw Error{ "无法创建 TAR 临时目录。", scratch->errorString () };
    QFile file ( scratch->filePath ( "inner.tar" ) );
    if ( !file.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) || file.write ( a.tarData ) != a.tarData.size ()
         || !file.flush () )
        throw Error{ "无法写入临时 TAR 文件。", file.errorString () };
    file.close ();
    return file.fileName ();
}
void unchanged ( const Archive& a )
{
    if ( a.zipxParts )
        a.zipxParts->unchanged ();
    const QFileInfo f ( a.path );
    if ( !f.isFile () || f.size () != a.size || f.lastModified () != a.modified )
        throw Error{ "压缩包已被修改或移动，请重新打开。", a.path };
}
void writeNames ( const QString& file, const QStringList& names )
{
    QFile f ( file );
    if ( !f.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
        throw Error{ "无法创建文件列表。", f.errorString () };
    for ( const QString& name : names )
    {
        if ( name.contains ( '\n' ) || name.contains ( '\r' ) )
            throw Error{ "文件名中含有换行符。", name };
        const auto line = QDir::toNativeSeparators ( name ).toUtf8 () + '\n';
        if ( f.write ( line ) != line.size () )
            throw Error{ "写入文件列表失败。", f.errorString () };
    }
    if ( !f.flush () )
        throw Error{ "写入文件列表失败。", f.errorString () };
}
QStringList readFlags ( int cp )
{
    return cp > 0 ? QStringList{ "-mcp=" + QString::number ( cp ) } : QStringList{};
}

void indexEntries ( Archive& a )
{
    if ( a.tarHardLinks )
        TarInput ( a ).indexLinks ( a );
    // Normalize once, then resolve each explicit and implicit folder exactly once.
    QSet<QString> keys;
    keys.reserve ( a.entries.size () );
    a.index.reserve ( a.entries.size () );
    auto registerName = [ & ] ( const Entry& e, int i )
    {
        bool ascii = true;
        for ( QChar ch : e.path )
        {
            if ( ch.unicode () >= 128 )
            {
                ascii = false;
                break;
            }
        }
        const auto key = ascii ? e.path.toLower () : e.path.normalized ( QString::NormalizationForm_C ).toCaseFolded ();
        if ( keys.contains ( key ) )
            throw Error{ "压缩包中有同名或大小写冲突的路径，请更换文件名后重试。", e.path };
        keys.insert ( key );
        a.index.insert ( e.path, i );
        a.children[ e.parent () ].append ( i );
    };
    for ( int i = 0; i < a.entries.size (); ++i )
    {
        auto& e = a.entries[ i ];
        e.path  = asPath ( e.path, e.folder );
        if ( !validPath ( e.path ) )
            throw Error{ "压缩包含有不安全或不兼容的文件名。", e.path };
        if ( e.link )
            throw Error{ "压缩包含有符号链接、硬链接或特殊条目，已停止处理。", e.path };
        registerName ( e, i );
        if ( e.folder )
        {
            ++a.folders;
            e.size   = 0;
            e.packed = 0;
        }
        else
        {
            ++a.files;
            if ( e.size > std::numeric_limits<qint64>::max () - a.unpacked )
                throw Error{ "解压大小超出可用范围。" };
            a.unpacked += std::max ( qint64 ( 0 ), e.size );
        }
        a.encrypted |= e.encrypted;
    }
    const int count = int ( a.entries.size () );
    for ( int i = 0; i < count; ++i )
    {
        // Appending a synthetic folder can move entries, so only keep values here.
        QString      parent = a.entries.at ( i ).parent ();
        const qint64 size   = a.entries.at ( i ).folder ? 0 : a.entries.at ( i ).size;
        const qint64 packed = a.entries.at ( i ).folder ? 0 : a.entries.at ( i ).packed;
        while ( !parent.isEmpty () )
        {
            auto index = a.index.value ( parent, -1 );
            if ( index < 0 )
            {
                Entry dir;
                dir.path   = parent;
                dir.folder = dir.synthetic = true;
                dir.size = dir.packed = 0;
                index                 = int ( a.entries.size () );
                registerName ( dir, index );
                a.entries.append ( std::move ( dir ) );
                ++a.folders;
            }
            auto& dir = a.entries[ index ];
            if ( !dir.folder )
                throw Error{ "文件和目录路径冲突。", parent };
            if ( size > 0 )
                dir.size += size;
            if ( packed > 0 && packed <= std::numeric_limits<qint64>::max () - dir.packed )
                dir.packed += packed;
            parent = dir.parent ();
        }
    }
}
} // namespace detail

QString Engine::executable ()
{
#ifdef Q_OS_WIN
    const QString bundled = QCoreApplication::applicationDirPath () + "/7z.exe";
    if ( QFileInfo ( bundled ).isFile () )
        return bundled;
    const QString installed = qEnvironmentVariable ( "ProgramFiles", "C:/Program Files" ) + "/7-Zip/7z.exe";
    if ( QFileInfo ( installed ).isFile () )
        return installed;
#else
    for ( const auto* name : { "7zz", "7z" } )
    {
        const auto file = QStandardPaths::findExecutable ( name );
        if ( !file.isEmpty () )
            return file;
    }
#endif
    return {};
}
void Engine::check () const
{
    if ( cancelled && cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}
void Engine::notify ( QString message, int percent )
{
    check ();
    label = std::move ( message );
    if ( progress )
        progress ( percent, label );
}

QByteArray Engine::command ( QStringList args, const QString& password, const QString& cwd, qint64 limit )
{
    check ();
    const auto exe = executable ();
    if ( exe.isEmpty () )
        throw Error{ "找不到 7-Zip 编解码器。", "请将 7z.exe 和 7z.dll 放在程序旁，或安装 7zz。" };
    if ( password.contains ( '\r' ) || password.contains ( '\n' ) || password.contains ( QChar::Null ) )
        throw Error{ "密码中不能包含换行符或空字符。" };
    const auto op = args.takeFirst ();
    args          = QStringList{ op, "-sccUTF-8", "-scsUTF-8", "-spd", "-ssc", "-bsp2" } + args;
#ifdef Q_OS_WIN
    if ( op == "a" && sharedSources )
        args.insert ( 1, "-ssw" );
#endif
    QProcess p;
    if ( !cwd.isEmpty () )
        p.setWorkingDirectory ( cwd );
#ifdef Q_OS_WIN
    p.setCreateProcessArgumentsModifier (
        [] ( QProcess::CreateProcessArguments* params )
        {
            params->flags |= CREATE_NO_WINDOW;
            if ( GetPriorityClass ( GetCurrentProcess () ) == BELOW_NORMAL_PRIORITY_CLASS )
                params->flags |= BELOW_NORMAL_PRIORITY_CLASS;
        }
    );
#endif
    p.start ( exe, args );
    if ( !p.waitForStarted () )
        throw Error{ "无法启动 7-Zip。", p.errorString () };
    // -p with no argument requests a password on standard input. It never
    // appears in the process command line, settings or diagnostic text.
    auto input = password.toUtf8 ();
    input.append ( '\n' );
    p.write ( input );
    if ( op == "a" )
        p.write ( input );
    input.fill ( '\0' );
    p.closeWriteChannel ();
    QByteArray   output, errors;
    const qint64 ceiling = limit ? limit : qint64 ( 256 ) * 1024 * 1024;
    int          shown   = -1;
    do
    {
        p.waitForFinished ( 35 );
        output += p.readAllStandardOutput ();
        const auto chunk = p.readAllStandardError ();
        errors += chunk;
        if ( errors.size () > 8192 )
            errors = errors.right ( 8192 );
        if ( output.size () > ceiling || ( cancelled && cancelled () ) )
        {
            p.kill ();
            p.waitForFinished ();
            check ();
            throw Error{ limit ? "预览内容过大，请先解压。" : "压缩文件目录超过可用内存限制。" };
        }
        const auto pct = chunk.lastIndexOf ( '%' );
        if ( progress && pct > 0 )
        {
            auto from = pct;
            while ( from > 0 && chunk.at ( from - 1 ) >= '0' && chunk.at ( from - 1 ) <= '9' )
                --from;
            bool      ok  = false;
            const int now = chunk.mid ( from, pct - from ).toInt ( &ok );
            if ( ok && now >= 0 && now <= 100 && shown != now )
            {
                shown = now;
                progress ( now, label );
            }
        }
    }
    while ( p.state () != QProcess::NotRunning );
    if ( p.exitStatus () != QProcess::NormalExit || p.exitCode () != 0 )
    {
        const auto detail = QString::fromUtf8 ( errors ).trimmed ();
        if ( detail.contains ( "password", Qt::CaseInsensitive )
             || ( !limit && output.contains ( "Enter password" ) && password.isEmpty () ) )
            throw Error{ password.isEmpty () ? "请输入压缩包密码。" : "密码错误或加密内容损坏。", {}, Error::Password };
        if ( detail.contains ( "CRC Failed" ) || detail.contains ( "Data Error" ) )
            throw Error{ "压缩包校验失败，数据可能已损坏。", detail };
        if ( op == "l" )
            throw Error{ "无法识别此文件，或压缩包已损坏。", detail };
        throw Error{
            "7-Zip 未能完成操作。",
            detail.isEmpty () && !limit ? QString::fromUtf8 ( output.right ( 1500 ) ) : detail
        };
    }
    return output;
}

Archive Engine::list ( const QString& file, const QString& password, int codepage )
{
    Archive   a;
    auto      input = detail::zipxInput ( file, codepage > 0, *this );
    QFileInfo fi ( input.last.isEmpty () ? file : input.last );
    if ( !fi.isFile () )
        throw Error{ "找不到压缩文件。", file };
    a.path             = fi.absoluteFilePath ();
    a.size             = fi.size ();
    a.modified         = fi.lastModified ();
    a.codepage         = codepage;
    const bool numeric = a.path.endsWith ( ".zipx.001", Qt::CaseInsensitive );
    const bool parts   = numeric || input.volumes > 1;
    if ( codepage > 0 && ( numeric || a.path.endsWith ( ".zipx", Qt::CaseInsensitive ) ) )
    {
        // Explicit code pages must be applied to legacy headers only. Some
        // readers otherwise reinterpret even entries that are already UTF-8.
        auto view = std::make_shared<QTemporaryDir> ( scratchTemplate ( temporaryRoot ) );
        if ( !view->isValid () )
            throw Error{ "无法准备 ZIPX 编码转换目录。", view->errorString () };
        auto single = a.path;
        if ( parts )
        {
            a.volumes   = input.volumes;
            a.format    = "zip";
            a.zipxParts = std::make_shared<detail::ZipxParts> ( a );
            single      = view->filePath ( "single.zip" );
            a.zipxParts->readSingle ( single, *this );
        }
        detail::ZipxNames ( codepage ).normalize ( single, view->filePath ( "names.zip" ), *this );
        if ( parts )
            QFile::remove ( single );
        a.zipxView = std::move ( view );
        detail::unchanged ( a );
    }
    else
        a.zipxView = std::move ( input.alias );
    if ( !parts && !a.zipxView
         && ( ( !forceExternal && !codepage && detail::readZip ( a, *this ) ) || detail::readZpaq ( a, *this )
              || detail::readAlzip ( a, *this ) || detail::readExtra ( a, *this ) ) )
    {
        detail::indexEntries ( a );
        return a;
    }
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    if ( !parts && !forceExternal && !codepage && password.isEmpty () && detail::readSeven ( a, *this ) )
    {
        if ( a.format == "zip" )
            detail::readExternalZipComments ( a, *this );
        detail::indexEntries ( a );
        return a;
    }
#endif
    auto args = QStringList{ "l", "-slt" } + detail::readFlags ( a.readCodepage () );
    args << "--" << a.source ();
    const auto data      = command ( args, password );
    bool       inEntries = false, active = false;
    Entry      e;
    auto       flush = [ & ]
    {
        if ( !active )
            return;
        if ( e.folder && ( e.path == "." || e.path == "./" || e.path == ".\\" ) )
        {
            active = false;
            e      = {};
            return;
        }
        a.entries.append ( std::move ( e ) );
        active = false;
        e      = {};
    };
    for ( qsizetype i = 0; i < data.size (); )
    {
        const auto newline = data.indexOf ( '\n', i );
        auto       line    = QByteArrayView ( data ).sliced ( i, ( newline < 0 ? data.size () : newline ) - i );
        if ( line.endsWith ( '\r' ) )
            line.chop ( 1 );
        i = newline < 0 ? data.size () : newline + 1;
        if ( !inEntries && line == "----------" )
        {
            inEntries = true;
            continue;
        }
        if ( line.isEmpty () )
        {
            flush ();
            continue;
        }
        auto separator = line.indexOf ( " = " );
        if ( separator < 0 )
            continue;
        auto key = line.first ( separator ), value = line.sliced ( separator + 3 );
        if ( !inEntries )
        {
            if ( key == "Type" )
                a.format = QString::fromUtf8 ( value ).toLower ();
            else if ( key == "Solid" )
                a.solid = value == "+";
            else if ( key == "Method" )
                a.method = QString::fromUtf8 ( value );
#ifdef Q_OS_WIN
            else if (
                !codepage && a.format == "tar" && key == "Characteristics" && value.contains ( "UTF8-ERROR" )
                && GetACP () != CP_UTF8
            )
                return list ( file, password, int ( GetACP () ) );
#endif
            else if ( key == "Volumes" && !a.zipxParts )
                a.volumes = std::max ( 1, value.toInt () );
            else if ( key == "Comment" && a.comment.isNull () )
                a.comment = QString::fromUtf8 ( value );
            continue;
        }
        if ( key == "Path" )
        {
            if ( active )
                throw Error{ "压缩包内的项目名称存在歧义。" };
            if ( !value.isValidUtf8 () )
                throw Error{ "无法解码文件名，请选择其他编码。" };
            e.path = QString::fromUtf8 ( value );
            active = true;
            if ( a.entries.size () % 1024 == 0 )
                check ();
            continue;
        }
        if ( !active && key == "Size" && a.entries.isEmpty ()
             && QStringList{ "gzip", "xz", "bzip2", "zstd", "lzma", "z" }.contains ( a.format ) )
        {
            // Raw compressed streams can have no Path field. 7-Zip derives
            // the extracted name from the input extension in this case.
            e.path = fi.completeBaseName ();
            if ( QStringList{ "tgz", "txz", "tbz", "tbz2", "tzst" }.contains ( fi.suffix ().toLower () ) )
                e.path += ".tar";
            active = true;
        }
        if ( !active )
            continue;
        if ( key == "Folder" )
            e.folder = value == "+";
        else if ( key == "Size" || key == "Packed Size" )
        {
            bool   ok;
            qint64 size = value.toLongLong ( &ok );
            if ( !ok && !value.isEmpty () )
                throw Error{ "压缩包中的文件大小超出范围。", e.path };
            if ( ok && size >= 0 )
                ( key == "Size" ? e.size : e.packed ) = size;
        }
        else if ( key == "Attributes" || key == "Mode" )
        {
            e.attributes = QString::fromUtf8 ( value );
            e.folder |= value.startsWith ( 'D' ) || value.startsWith ( 'd' ) || value.contains ( " dr" );
            e.link |= value.startsWith ( 'l' ) || value.contains ( " l" ) || value.contains ( "Reparse" );
        }
        else if ( key == "Encrypted" )
            e.encrypted = value == "+";
        else if ( key == "Modified" )
            e.modified = QString::fromUtf8 ( value.first ( std::min ( qsizetype ( 19 ), value.size () ) ) );
        else if ( key == "CRC" )
            e.crc = QString::fromUtf8 ( value );
        else if ( key == "Method" )
            e.method = QString::fromUtf8 ( value );
        else if ( key == "Comment" )
            e.comment = QString::fromUtf8 ( value );
        else if ( a.format == "tar" && key == "Hard Link" && !value.isEmpty () )
            a.tarHardLinks = true;
        else if ( a.format == "tar" && key == "Characteristics" )
        {
            if ( value == "1" || value.startsWith ( "1 " ) )
                a.tarHardLinks = true;
            e.link |= value == "2" || value.startsWith ( "2 " );
        }
        else if ( key == "Symbolic Link" || key == "Hard Link" || key == "Reparse" )
            e.link |= !value.isEmpty () && value != "-";
        else if ( key == "Anti" || key == "Alternate Stream" )
            e.link |= value == "+";
    }
    flush ();
    if ( !inEntries || a.format.isEmpty () )
        throw Error{ "无法读取压缩包中的文件列表。" };
    if ( !parts && a.format == "zip" && a.volumes == 1 )
        detail::readExternalZipComments ( a, *this );
    if ( parts && a.zipx () && !a.zipxParts )
        a.zipxParts = std::make_shared<detail::ZipxParts> ( a );
    detail::indexEntries ( a );
    return a;
}

void Engine::checkDictionary ( const Archive& a ) const
{
    if ( a.format != "rar5" && a.format != "rar" && a.format != "7z" && a.format != "xz" && a.format != "lzma" )
        return;
    // The handler and -slt both report LZMA2:31 (log2 bytes), LZMA:1536m
    // and RAR5 v7:12G:m3. Check before either native or external decoding.
    static const QRegularExpression dictionary (
        R"((?:^|\s)(?:LZMA2?|v\d+c?(?::m\d+)?):(\d+)([KMG]?)(?=[:\s]|$))",
        QRegularExpression::CaseInsensitiveOption
    );
    const auto cap         = quint64 ( std::clamp ( maxDictionaryGiB, 1, 64 ) ) << 30;
    auto       checkMethod = [ & ] ( const QString& method )
    {
        auto matches = dictionary.globalMatch ( method );
        while ( matches.hasNext () )
        {
            const auto match = matches.next ();
            const auto value = match.capturedView ( 1 ).toULongLong ();
            const auto unit  = match.capturedView ( 2 );
            const int  shift =
                unit.isEmpty () ? 0 : 10 * ( QStringLiteral ( "KMG" ).indexOf ( unit, 0, Qt::CaseInsensitive ) + 1 );
            const bool tooBig = shift ? value > ( cap >> shift ) : value >= 64 || ( quint64 ( 1 ) << value ) > cap;
            if ( tooBig )
                throw Error{ QString ( "解压字典超过 %1 GiB 上限。请在解压设置中调整。" ).arg ( cap >> 30 ), method };
        }
    };
    // 7-Zip exposes the maximum dictionary per codec at archive level.
    if ( !a.method.isEmpty () )
        checkMethod ( a.method );
    else
        for ( const auto& item : a.entries )
            if ( !item.method.isEmpty () )
                checkMethod ( item.method );
}

Archive Engine::open ( const QString& file, const QString& password, int codepage )
{
    notify ( "正在读取压缩目录" );
    // Limit the fast reader to the outer, uncompressed TAR. Nested streams
    // and code-page overrides retain their existing codec and cache paths.
    if ( !forceExternal && password.isEmpty () && !codepage && file.endsWith ( ".tar", Qt::CaseInsensitive ) )
    {
        Archive tar;
        if ( detail::readPlainTar ( tar, file, *this ) )
        {
            detail::indexEntries ( tar );
            return tar;
        }
    }
    auto a = list ( file, password, codepage );
    if ( ( a.format == "zip" || a.format == "7z" ) && a.volumes == 1 && !a.encrypted && a.entries.size () == 1
         && detail::layerName ( a.entries.constFirst ().path ) )
    {
        checkDictionary ( a );
        return openAdaptive ( a );
    }
    const auto                      lower = a.path.toLower ();
    static const QRegularExpression compressedTar ( R"(\.(tar\.(gz|bz2|xz|zst|lzma)|tgz|txz|tbz2?|tzst)$)" );
    if ( a.files == 1 && compressedTar.match ( lower ).hasMatch ()
         && QStringList{ "gzip", "xz", "bzip2", "zstd", "lzma" }.contains ( a.format ) )
    {
        // The TGZ/TBZ switches affect the wrapping stream only. Keep TXZ
        // and other archive types on their existing one-step extraction path.
        if ( a.format == "gzip" || a.format == "bzip2" )
        {
            constexpr qint64 large = 128 * 1024 * 1024;
            if ( !combineTar || ( !combineLargeTar && ( a.size > large || a.unpacked > large ) ) )
                return a;
        }
        checkDictionary ( a );
        Archive inner;
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
        if ( !detail::readTarMemory ( a, inner, *this ) )
#endif
        {
            std::shared_ptr<QTemporaryDir> temp;
            QString                        path;
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
            // Even when TAR metadata requires the external reader, the outer
            // stream may already have been decoded and verified in full.
            if ( !inner.tarData.isNull () )
            {
                check ();
                detail::checkSpace (
                    temporaryRoot.isEmpty () ? QDir::tempPath () : temporaryRoot,
                    inner.tarData.size (),
                    false
                );
                std::unique_ptr<QTemporaryDir> scratch;
                path = detail::externalSource ( inner, scratch, temporaryRoot );
                temp = std::move ( scratch );
                check ();
                detail::unchanged ( a );
            }
            else
#endif
            {
                temp = std::make_shared<QTemporaryDir> ( scratchTemplate ( temporaryRoot ) );
                if ( !temp->isValid () )
                    throw Error{ "无法创建 TAR 临时目录。", temp->errorString () };
                auto res = extract ( a, { temp->path (), {}, Conflict::Skip }, password );
                if ( res.roots.size () != 1 )
                    throw Error{ "无法确定内部 TAR 文件名。" };
                path = res.roots.constFirst ();
            }
            inner = list ( path, password, 0 );
            if ( inner.format != "tar" )
                throw Error{ "压缩内容不是 TAR 文件。" };
            inner.cache = std::move ( temp );
            inner.inner = inner.path;
        }
        inner.modified = a.modified;
        inner.size     = a.size;
        inner.path     = a.path;
        inner.format   = "tar."
                       + ( a.format == "gzip"    ? QStringLiteral ( "gz" )
                           : a.format == "bzip2" ? QStringLiteral ( "bz2" )
                           : a.format == "zstd"  ? QStringLiteral ( "zst" )
                                                 : a.format );
        return inner;
    }
    return a;
}

int Engine::test ( const Archive& a, const QString& password, int* lzma2Blocks, int* deflateSegments, int* rarReaders )
{
    if ( rarReaders )
        *rarReaders = 0;
    if ( deflateSegments )
        *deflateSegments = 0;
#ifdef Q_OS_WIN
    const detail::WorkerPreference preference;
#endif
    detail::unchanged ( a );
    checkDictionary ( a );
    notify ( "正在测试压缩包" );
    const int blocks = !password.isEmpty () ? 0
                     : a.format == "xz"     ? detail::decodeXzBlocks ( a, *this )
                                             : detail::decodeSevenBlocks ( a, *this );
    if ( lzma2Blocks )
        *lzma2Blocks = blocks;
    if ( blocks )
    {
        check ();
        detail::unchanged ( a );
        return 0;
    }
    if ( a.nativeZip && !forceExternal )
    {
        const int streamed = detail::testZip ( a, *this, deflateSegments );
        check ();
        detail::unchanged ( a );
        return streamed;
    }
    if ( a.nativeTar && !forceExternal )
    {
        detail::verifyPlainTar ( a, *this );
        check ();
        detail::unchanged ( a );
        return 0;
    }
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    if ( a.nativeSeven && !forceExternal && password.isEmpty () && detail::testSeven ( a, *this, password, rarReaders ) )
    {
        check ();
        detail::unchanged ( a );
        return 0;
    }
#endif
    if ( a.alzip || a.extra || a.zpaq )
    {
        if ( a.zpaq )
            detail::processZpaq ( a, *this );
        else if ( a.extra )
            detail::processExtra ( a, *this );
        else
            detail::processAlzip ( a, *this );
        detail::unchanged ( a );
        return 0;
    }
    command ( { "t", "-mmt=on", "--", a.zipxView ? a.source () : a.path }, password );
    if ( a.cache || !a.tarData.isNull () )
    {
        std::unique_ptr<QTemporaryDir> scratch;
        command ( { "t", "--", detail::externalSource ( a, scratch, temporaryRoot ) }, password );
    }
    return 0;
}
QByteArray Engine::preview ( const Archive& a, const QString& member, const QString& password )
{
    detail::unchanged ( a );
    checkDictionary ( a );
    const auto& e = a.entry ( member );
    if ( e.folder )
        throw Error{ "请选择文件。" };
    if ( e.size > previewLimit )
        throw Error{ "仅支持预览 32 MB 以内的文件，请先解压。", member };
    if ( e.encrypted && password.isEmpty () )
        throw Error{ "请输入压缩包密码。", {}, Error::Password };
    notify ( "正在读取 " + e.name () );
    if ( a.nativeZip )
        return detail::readMember ( a, e );
    if ( a.zpaq )
        return detail::processZpaq ( a, *this, { a.index.value ( member ) }, {}, true );
    if ( a.alzip )
        return detail::processAlzip ( a, *this, { a.index.value ( member ) }, {}, true );
    if ( a.extra )
        return detail::processExtra ( a, *this, { a.index.value ( member ) }, {}, true );
    if ( a.tarHardLinks || a.nativeTar )
    {
        detail::TarInput tar ( a );
        tar.seek ( e );
        auto bytes = tar.stream.read ( e.size );
        if ( bytes.size () != e.size )
            throw Error{ "读取 TAR 内容失败。", member };
        return bytes;
    }
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    if ( a.nativeSeven && !forceExternal && password.isEmpty () )
    {
        QByteArray data;
        if ( detail::previewSeven ( a, e, *this, data, password ) )
            return data;
    }
#endif
    auto args = QStringList{ "x", "-so", "-bso2", "-bse2" } + detail::readFlags ( a.readCodepage () );
    std::unique_ptr<QTemporaryDir> scratch;
    args << "--" << detail::externalSource ( a, scratch, temporaryRoot ) << QDir::toNativeSeparators ( member );
    auto data = command ( args, password, {}, previewLimit );
    if ( e.size >= 0 && data.size () != e.size )
        throw Error{ "预览长度不符，请检查压缩包或文件名编码。", member };
    return data;
}

QStringList Pack::parseSuffixes ( const QString& text )
{
    static const QRegularExpression separator ( R"([,，;；\s]+)" );
    QStringList                     result;
    for ( auto token : text.split ( separator, Qt::SkipEmptyParts ) )
    {
        if ( token.startsWith ( "*." ) )
            token.remove ( 0, 2 );
        else if ( token.startsWith ( '.' ) )
            token.remove ( 0, 1 );
        if ( !validPath ( token ) || token.contains ( '/' ) || token.startsWith ( '.' ) )
            throw Error{ "请输入扩展名，例如 *.tmp、bak 或 tar.gz。", token };
        const auto suffix = '.' + token.toCaseFolded ();
        if ( !result.contains ( suffix ) )
            result.append ( suffix );
    }
    return result;
}

bool Pack::excludes ( QStringView name ) const
{
    if ( skipThumbs
         && ( name.compare ( u"Thumbs.db", Qt::CaseInsensitive ) == 0
              || name.endsWith ( u"/Thumbs.db", Qt::CaseInsensitive ) ) )
        return true;
    for ( const auto& suffix : excludedSuffixes )
        if ( name.endsWith ( suffix, Qt::CaseInsensitive ) )
            return true;
    return false;
}

QStringList Engine::inputList (
    const QStringList&      inputs,
    const QString&          output,
    QHash<QString, qint64>* added,
    Sources*                stats
)
{
    auto account = [ stats ] ( const QFileInfo& item )
    {
        if ( stats && item.isFile () )
        {
            const auto length = item.size ();
            ++stats->files;
            stats->bytes += std::min<qint64> ( length, INT64_MAX - stats->bytes );
            // Keep up to two examples per size to recognize repeated snapshots
            // without a second walk or opening every small file.
            if ( stats->samples && stats->bytes < 128LL * 1024 * 1024 && length > 0 && length <= 64 * 1024
                 && ( stats->samples->size () < 16 || stats->samples->contains ( length ) ) )
            {
                auto& pair = ( *stats->samples )[ length ];
                if ( pair.size () < 2 )
                    pair.append ( item.filePath () );
            }
        }
    };
    if ( inputs.isEmpty () )
        throw Error{ "请先添加文件或文件夹。" };
    QSet<QString> names;
    QStringList   result;
    const auto    target = fullPath ( output );
    for ( const auto& file : inputs )
    {
        check ();
        const QFileInfo f ( file );
        const auto      src = fullPath ( file );
        if ( stats && stats->storeHardLinks )
            detail::checkTarPath ( src );
        if ( !f.exists () || detail::linked ( f ) || ( !f.isFile () && !f.isDir () ) )
            throw Error{ "找不到此项目，或项目是链接。", file };
        if ( !validPath ( f.fileName () ) )
            throw Error{ "文件名不适合跨平台压缩。", file };
        if ( stats && stats->filter && f.isFile () && stats->filter->excludes ( f.fileName () ) )
            continue;
        if ( equivalent ( src, target ) || ( f.isDir () && equivalent ( target.left ( src.size () + 1 ), src + '/' ) ) )
            throw Error{ "请将压缩包保存到源文件夹之外。", src };
        auto key = f.fileName ().normalized ( QString::NormalizationForm_C ).toCaseFolded ();
        if ( names.contains ( key ) )
            throw Error{ "要打包的项目重名，请先改名或分别压缩。", file };
        names.insert ( key );
        account ( f );
        if ( added )
            added->insert ( f.fileName (), f.isDir () ? -1 : f.size () );
        if ( f.isDir () && !( stats && stats->topLevelOnly ) )
        {
            QDirIterator it (
                src,
                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                QDirIterator::Subdirectories
            );
            while ( it.hasNext () )
            {
                check ();
                const auto item = it.nextFileInfo ();
                if ( stats && stats->storeHardLinks )
                    detail::checkTarPath ( item.filePath (), false );
                if ( detail::linked ( item ) || ( !item.isFile () && !item.isDir () )
                     || !validPath ( item.fileName () ) )
                    throw Error{ "源文件夹含有链接或不兼容的名称。", item.filePath () };
                if ( stats && stats->filter && item.isFile () && stats->filter->excludes ( item.fileName () ) )
                {
                    const auto relative = QDir ( src ).relativeFilePath ( item.filePath () );
                    stats->omitted.append (
                        stats->filter->skipRoot && inputs.size () == 1 ? relative : f.fileName () + '/' + relative
                    );
                    continue;
                }
                account ( item );
                if ( added )
                    added->insert (
                        f.fileName () + '/' + QDir ( src ).relativeFilePath ( item.filePath () ),
                        item.isDir () ? -1 : item.size ()
                    );
            }
        }
        result << src;
    }
    return result;
}

QString Engine::create ( const Pack& s, QString* encoder )
{
#ifdef Q_OS_WIN
    const detail::WorkerPreference preference;
#endif
    if ( encoder )
        *encoder = s.format == "zpaq" ? "libzpaq" : "7z";
    if ( s.path.isEmpty () || !packFormats ().contains ( s.format ) || s.level < 0 || s.level > 9 )
        throw Error{ "请选择有效的压缩格式、文件名和压缩等级。" };
    const QString format = canonicalFormat ( s.format );
    const bool    single = rawStream ( s.format );
    if ( single && ( s.inputs.size () != 1 || !QFileInfo ( s.inputs.constFirst () ).isFile () ) )
        throw Error{ "GZ、BZ2 和 XZ 仅支持单个文件。多个文件请使用 TAR.GZ、TAR.BZ2 或 TAR.XZ。" };
    if ( !s.password.isEmpty () && format != "zip" && format != "7z" )
        throw Error{ "只有 ZIP、ZIPX 和 7Z 支持密码。" };
    if ( format == "zip"
         && std::any_of (
             s.password.begin (),
             s.password.end (),
             [] ( QChar c )
             {
                 return c.unicode () < 32 || c.unicode () > 126;
             }
         ) )
        throw Error{ "ZIP 密码仅支持英文、数字和半角符号。使用中文密码请选择 7Z。" };
    const auto      output = fullPath ( s.path );
    const QFileInfo dst ( output );
    const bool      split    = s.volumeMiB > 0;
    const bool      zipParts = split && s.format == "zip";
    if ( zipParts && dst.suffix ().compare ( "zip", Qt::CaseInsensitive ) != 0 )
        throw Error{ "ZIP 分卷的最后一卷需要使用 .zip 扩展名。" };
    if ( zipParts && s.volumeMiB > 4096 )
        throw Error{ "每卷 ZIP 最大为 4 GiB 减 1 字节。" };
    const bool selfExtracting = s.format == "exe";
    if ( selfExtracting && split )
        throw Error{ "自解压文件不支持分卷，请改用 7Z。" };
    if ( selfExtracting && dst.suffix ().compare ( "exe", Qt::CaseInsensitive ) != 0 )
        throw Error{ "自解压文件需要使用 .exe 扩展名。" };
    if ( split && format != "zip" && format != "7z" )
        throw Error{ "分卷仅支持 ZIP、ZIPX 和 7Z。" };
    if ( split && QFileInfo::exists ( output + ".001" ) )
        throw Error{ "分卷文件已存在。", output + ".001" };
    if ( detail::linked ( dst ) || ( dst.exists () && ( !s.replace || !dst.isFile () || split ) ) )
        throw Error{ "目标文件已存在，请更换文件名。", output };
    notify ( "正在检查源文件" );
    // The native ZIP and 7z writers validate and enumerate their own tree.
    // Only walk it here when using a different encoder or fallback below.
    Sources    stats;
    const bool nativeSevenCandidate = !forceExternal && s.format == "7z" && !split && s.password.isEmpty ()
                                   && ( s.method.isEmpty () || s.method.compare ( "LZMA2", Qt::CaseInsensitive ) == 0
                                        || s.method.startsWith ( "LZMA2:", Qt::CaseInsensitive )
                                        || s.method.compare ( "Copy", Qt::CaseInsensitive ) == 0
                                        || s.method.compare ( "Store", Qt::CaseInsensitive ) == 0 );
    const bool autoSeven =
        nativeSevenCandidate && s.solid && !s.threads && ( !threads || s.independentThreads ) && s.method.isEmpty ();
    QHash<qint64, QStringList> samples;
    if ( autoSeven && s.level == 5 )
        stats.samples = &samples;
    stats.storeHardLinks = s.storeHardLinks && format.section ( '.', 0, 0 ) == "tar";
    if ( stats.storeHardLinks )
        detail::checkTarPath ( output );
    if ( s.skipThumbs || !s.excludedSuffixes.isEmpty () )
        stats.filter = &s;
#ifdef ASTRA_NATIVE_7Z_ENC
    stats.topLevelOnly = ( ( !forceExternal && s.format == "zip" ) || nativeSevenCandidate ) && !s.skipRoot;
#else
    stats.topLevelOnly = !forceExternal && s.format == "zip" && !s.skipRoot;
#endif
    if ( format == "iso" || ( !forceExternal && format == "tar" && tarUtf8 && !s.storeHardLinks && !s.skipRoot ) )
        stats.topLevelOnly = true;
    auto inputs = inputList ( s.inputs, output, nullptr, &stats );
    if ( inputs.isEmpty () )
        throw Error{ "所有源文件都被排除了，请检查压缩设置。" };
    if ( s.skipRoot && s.inputs.size () == 1 && QFileInfo ( inputs.first () ).isDir () )
    {
        const QDir root ( inputs.first () );
        inputs.clear ();
        for (
            const auto& item :
            root.entryInfoList ( QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden )
        )
            if ( !item.isFile () || !s.excludes ( item.fileName () ) )
                inputs.append ( item.absoluteFilePath () );
        if ( inputs.isEmpty () )
            throw Error{ "文件夹为空，请保留根目录。" };
    }
    detail::ensureDirectory ( dst.absolutePath () );
    QTemporaryDir temp ( dst.absolutePath () + "/.astrazip-XXXXXX" );
    if ( !temp.isValid () )
        throw Error{ "无法创建压缩临时目录。", temp.errorString () };
    if ( format == "iso" )
    {
        if ( forceExternal )
            throw Error{ "7-Zip 不支持创建 ISO，请将引擎切回自动。" };
        const auto part = temp.filePath ( "archive.iso" );
        notify ( "正在创建光盘映像 " + dst.fileName () );
        const bool udf = detail::writeIso ( part, inputs, s, *this );
        notify ( "正在保存光盘映像", 100 );
        publish ( part, output, s.replace );
        if ( encoder )
            *encoder = udf ? "astrazip-udf" : "astrazip-iso";
        return output;
    }
    if ( format == "zpaq" )
    {
        const auto part = temp.filePath ( "archive.zpaq" );
        notify ( "正在压缩 " + dst.fileName () );
        detail::writeZpaq ( part, inputs, s, *this );
        if ( s.verify )
            test ( open ( part ) );
        notify ( "正在保存压缩包", 100 );
        publish ( part, output, s.replace );
        return output;
    }
    const QString listFile = temp.filePath ( "input.txt" );
    const auto    first    = format.section ( '.', 0, 0 );
    const auto    part     = temp.filePath ( "archive." + ( selfExtracting ? s.format : first ) );
    QStringList   args{
        "a",
        "-t" + first,
        "-sse",
        s.threads > 0 ? "-mmt=" + QString::number ( s.threads ) : QString ( "-mmt=on" )
    };
    // Tune independent LZMA2 chunks without changing the user's solid groups.
    // Manual codecs, explicit thread limits and multi-volume jobs take precedence.
    constexpr qint64 MiB = 1 << 20;
    const bool largeFile = autoSeven && ( s.level == 5 || s.level == 9 ) && stats.bytes >= 128 * MiB && stats.files == 1
                        && inputs.size () == 1 && QFileInfo ( inputs.first () ).isFile ();
    if ( largeFile || ( autoSeven && s.level == 5 && stats.bytes >= 128 * MiB ) )
    {
        int    cores     = QThread::idealThreadCount ();
        qint64 available = 0;
#ifdef Q_OS_WIN
        DWORD_PTR processMask{}, systemMask{};
        if ( GetProcessAffinityMask ( GetCurrentProcess (), &processMask, &systemMask ) )
            cores = std::min ( cores, std::popcount ( processMask ) );
        MEMORYSTATUSEX status{};
        status.dwLength = sizeof ( status );
        if ( GlobalMemoryStatusEx ( &status ) )
            available = qint64 ( status.ullAvailPhys / MiB );
#endif
        int workers = std::min ( cores / 2, largeFile ? 8 : 4 );
        if ( available > 0 )
            workers = std::min ( workers, int ( available / ( largeFile ? 512 : 1024 ) ) );
        if ( workers >= 2 )
        {
            auto method =
                largeFile ? detail::sevenMethod ( inputs.first (), stats.bytes, s.level, workers ) : QString{};
            if ( method.isEmpty () && s.level == 5 )
            {
                workers          = std::min ( workers, 4 );
                const auto block = std::max<qint64> ( ( stats.bytes - 1 ) / ( workers * MiB ) + 1, 32 );
                if ( block < 128 )
                    method = QString ( "LZMA2:c=%1m" ).arg ( block );
            }
            if ( !method.isEmpty () )
            {
                args.last () = "-mmt=" + QString::number ( workers * 2 );
                args << "-m0=" + method;
            }
        }
    }
    else if ( autoSeven && s.level == 5 && stats.files >= 512 && stats.bytes / stats.files <= 64 * 1024 )
    {
        args << "-m0=" + detail::documentMethod ( samples, stats.bytes, stats.files );
    }
    if ( selfExtracting )
    {
        const auto tool = executable ();
        if ( tool.isEmpty () )
            throw Error{ "未找到 7-Zip。" };
        // Only the standard interactive extraction module bundled with 7-Zip.
        const QFileInfo stub ( QFileInfo ( tool ).dir (), "7z.sfx" );
        if ( !stub.isFile () )
            throw Error{ "缺少标准自解压模块 7z.sfx，请检查安装目录。" };
        args << "-sfx" + QDir::toNativeSeparators ( stub.absoluteFilePath () );
    }
    if ( first != "tar" )
        args << "-mx=" + QString::number ( single ? std::max ( 1, s.level ) : s.level );
    else
    {
#ifdef Q_OS_WIN
        args << "-mcp=" + QString::number ( tarUtf8 ? CP_UTF8 : GetACP () );
#endif
        if ( stats.storeHardLinks )
            args << "-snh";
    }
    if ( first == "zip" )
    {
        if ( s.utf8 )
            args << "-mcu=on";
        args << ( s.preserveNtfs ? "-mtc=on" : "-mtc=off" );
    }
    if ( s.format == "zipx" && s.method.isEmpty () && s.level > 0 )
        args << "-mm=LZMA";
    if ( !s.method.isEmpty () && ( first == "zip" || first == "7z" ) )
        args << ( first == "zip" ? QString ( "-mm=" ) : QString ( "-m0=" ) ) + s.method;
    if ( first == "7z" )
    {
        // Limit groups of related files independently of the LZMA2 chunk
        // size selected above for parallel work within a large member.
        if ( s.solid && s.solidMiB > 0 )
            args << "-ms=" + QString::number ( s.solidMiB ) + "m";
        else
            args << ( s.solid ? "-ms=on" : "-ms=off" );
    }
    if ( !s.password.isEmpty () )
    {
        args << "-p";
        if ( first == "zip" )
            args << "-mem=AES256";
        else if ( s.hideNames )
            args << "-mhe=on";
    }
    if ( split && !zipParts )
        args << "-v" + QString::number ( s.volumeMiB ) + "m";
    args << part << "@" + listFile;
    notify ( "正在压缩 " + dst.fileName () );
    const QString complete = selfExtracting ? part : temp.filePath ( "archive." + format );
    bool streamedXz = false;
    qint64     bytes       = 0;
    const bool zipOrTar    = detail::writeZipOrTar ( part, inputs, s, *this, &bytes );
    const bool nativeSeven = !zipOrTar && detail::writeFastSeven ( part, inputs, s, *this, &bytes );
    const bool native      = zipOrTar || nativeSeven;
    if ( !native )
    {
        if ( stats.topLevelOnly )
        {
            stats.topLevelOnly = false;
            inputList ( s.inputs, output, nullptr, &stats );
        }
        if ( !stats.omitted.isEmpty () )
        {
            // -spd is deliberate. Always pass exact relative paths, never
            // user-provided wildcards that can change the input selection.
            const auto excluded = temp.filePath ( "excluded.txt" );
            detail::writeNames ( excluded, stats.omitted );
            args.insert ( 1, "-x@" + excluded );
        }
        detail::writeNames ( listFile, inputs );
#ifdef ASTRA_NATIVE_7Z_ENC
        // Hard links still require a complete inner archive for alias validation.
        if ( ( format == "xz" || format == "tar.xz" ) && !stats.storeHardLinks )
        {
            streamedXz = detail::writeFastXz (
                complete, inputs, stats.bytes, first == "tar" ? args : QStringList{}, s, *this
            );
            if ( streamedXz && encoder )
                *encoder = "astrazip-xz";
        }
#endif
        if ( !streamedXz )
            command ( args, s.password );
        // Check the inner TAR before wrapping or publishing it. A codec-side
        // name conversion must never leave an alias pointing outside the set.
        if ( stats.storeHardLinks )
            list ( part, {}, 0 );
    }
    else if ( encoder )
        *encoder = nativeSeven ? "astrazip-7z" : s.format == "tar" ? "astrazip-tar" : "astrazip";
    if ( !s.comment.isEmpty () && first == "zip" && !split )
        detail::setComment ( complete, s.comment, utf8Comment );
    if ( first != format && !streamedXz )
    {
        const auto t = format == "tar.gz" ? "gzip" : format == "tar.bz2" ? "bzip2" : "xz";
        notify ( "正在压缩 TAR 数据" );
        command (
            { "a",
                QString ( "-t" ) + t,
                "-mx=" + QString::number ( std::max ( 1, s.level ) ),
                "-sse",
                format == "tar.xz" && s.threads > 0 ? "-mmt=" + QString::number ( s.threads ) : QString ( "-mmt=on" ),
                "--",
                complete,
                part }
        );
    }
    if ( zipParts )
    {
        notify ( "正在整理 ZIP 分卷" );
        const qint64 limit = std::min<qint64> ( qint64 ( s.volumeMiB ) * 1024 * 1024, UINT32_MAX );
        const auto   files = detail::splitZip ( complete, temp.filePath ( "part" ), limit, *this );
        if ( s.verify )
        {
            notify ( "正在验证 ZIP 分卷" );
            command ( { "t", "-mmt=on", "--", files.last () }, s.password );
        }
        QStringList destinations;
        for ( int i = 0; i < files.size (); ++i )
        {
            auto dest = i == files.size () - 1 ? output : output.chopped ( 3 ) + QFileInfo ( files[ i ] ).suffix ();
            const QFileInfo target ( dest );
            if ( target.exists () || detail::linked ( target ) )
                throw Error{ "分卷文件已存在，请更换文件名。", dest };
            destinations << dest;
        }
        notify ( "正在保存 ZIP 分卷", 100 );
        int moved = 0;
        try
        {
            for ( ; moved < files.size (); ++moved )
            {
                check ();
                publish ( files[ moved ], destinations[ moved ], false );
            }
        }
        catch ( ... )
        {
            while ( moved > 0 )
            {
                --moved;
                QFile::rename ( destinations[ moved ], files[ moved ] );
            }
            throw;
        }
        return output;
    }
    if ( s.verify )
    {
        notify ( "正在验证新压缩包" );
        // Read the physical file rather than interpreting a user's filename
        // as a nested layer. Unsupported streams still get the full codec test.
        const bool verifyBlocks = nativeSeven || largeFile || streamedXz;
        if ( native || verifyBlocks )
        {
            auto verifier = *this;
            if ( s.threads > 0 )
                verifier.threads = s.threads;
            const auto created = verifyBlocks ? verifier.list ( complete, {}, 0 ) : verifier.open ( complete );
#ifdef Q_OS_WIN
            // Validation of a just-created single stream can reuse a fraction
            // of the encoder budget. The regular test and extract paths keep
            // their own buffer limits, as do manually limited jobs.
            if ( ( nativeSeven || streamedXz ) && stats.files == 1 && created.unpacked >= ( 1LL << 31 )
                 && !s.threads && !threads && memoryMiB == 384 && s.method.isEmpty ()
                 && ( s.level == 5 || s.level == 9 ) )
            {
                MEMORYSTATUSEX mem{};
                mem.dwLength = sizeof ( mem );
                if ( GlobalMemoryStatusEx ( &mem ) )
                {
                    const auto available = std::min ( mem.ullAvailPhys, mem.ullAvailPageFile );
                    const int limit = std::clamp ( maxDictionaryGiB, 1, 12 ) * 256;
                    verifier.memoryMiB = std::max ( memoryMiB, int ( std::min<quint64> ( limit, available / ( 5 << 20 ) ) ) );
                }
            }
#endif
            verifier.test ( created );
        }
        else
            command ( { "t", "-mmt=on", "--", complete + ( split ? ".001" : "" ) }, s.password );
    }
    notify ( "正在保存压缩包", 100 );
    if ( !split )
    {
        publish ( complete, output, s.replace );
        return output;
    }
    const auto volumes = QDir ( temp.path () ).entryList ( { QFileInfo ( complete ).fileName () + ".*" }, QDir::Files );
    if ( volumes.isEmpty () )
        throw Error{ "未生成分卷文件。" };
    QList<QPair<QString, QString>> done;
    try
    {
        for ( const auto& file : volumes )
        {
            const QString dest = output + "." + QFileInfo ( file ).suffix ();
            auto          src  = temp.filePath ( file );
            publish ( src, dest, false );
            done.append ( { dest, src } );
        }
    }
    catch ( ... )
    {
        for ( const auto& [ out, src ] : std::as_const ( done ) )
            QFile::rename ( out, src );
        throw;
    }
    return output + ".001";
}

QString Engine::convert ( const Archive& a, Pack opts, const QString& password )
{
    if ( equivalent ( a.path, fullPath ( opts.path ) ) )
        throw Error{ "转换格式时请另选目标文件。" };
    QTemporaryDir temp ( scratchTemplate ( temporaryRoot ) );
    if ( !temp.isValid () )
        throw Error{ "无法创建转换目录。", temp.errorString () };
    opts.inputs = extract ( a, { temp.path (), {}, Conflict::Skip }, password ).roots;
    return create ( opts );
}

void Engine::copyFile ( const QString& src, const QString& dst )
{
    QFile from ( src ), to ( dst );
    if ( !from.open ( QIODevice::ReadOnly ) || !to.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
        throw Error{ "无法创建编辑副本。", src };
    QByteArray chunk ( 1024 * 1024, Qt::Uninitialized );
    while ( !from.atEnd () )
    {
        check ();
        const auto len = from.read ( chunk.data (), chunk.size () );
        if ( len <= 0 || to.write ( chunk.constData (), len ) != len )
            throw Error{ "复制失败，请检查磁盘空间。", dst };
    }
    to.setFileTime ( QFileInfo ( src ).lastModified (), QFileDevice::FileModificationTime );
    if ( !to.flush () )
        throw Error{ "无法写入临时副本。", dst };
}

void Engine::edit (
    const Archive&                                a,
    const Edit&                                   op,
    const std::function<void ( const Archive& )>& beforeCommit,
    const QString&                                password
)
{
    detail::unchanged ( a );
    checkDictionary ( a );
    const bool             extended = a.zipx ();
    QString                encoder, member, cipher;
    QHash<QString, qint64> added;
    if ( op.mode == Edit::Document )
    {
        if ( op.paths.size () != 1 || !QFileInfo ( op.paths.front () ).isFile () )
            throw Error{ "一次只能回写一个已有文档。" };
        member = ( op.target.isEmpty () ? QString () : op.target + '/' ) + QFileInfo ( op.paths.first () ).fileName ();
        const auto& existing = a.entry ( member );
        if ( !a.canUpdateDocument ( existing ) )
            throw Error{ "此文档不能回写，请另存为新文件。", member };
        if ( extended )
        {
            encoder = zipxEncoder ( existing );
            cipher  = zipxCipher ( existing );
        }
    }
    else if ( !a.editable () )
        throw Error{ "当前压缩包为只读。请另存为未加密的 ZIP、7Z 或 TAR。" };
    if ( extended && ( a.encrypted || a.zipxParts ) )
    {
        // Verify the original, including entries about to be replaced or deleted.
        if ( a.encrypted && password.isEmpty () )
            throw Error{ "请输入压缩包密码。", {}, Error::Password };
        test ( a, password );
    }
    notify ( "正在准备修改副本" );
    QTemporaryDir temp ( QFileInfo ( a.path ).absolutePath () + "/.astrazip-XXXXXX" );
    if ( !temp.isValid () )
        throw Error{ "无法创建修改副本。", temp.errorString () };
    const auto copy  = temp.filePath ( "editing." + a.format );
    const auto names = temp.filePath ( "operation.txt" );
    if ( op.mode != Edit::Comment && !op.target.isEmpty () && !validPath ( op.target ) )
        throw Error{ "名称无效。", op.target };
    QStringList args;
    QString     cwd;
    if ( op.mode == Edit::Rename || op.mode == Edit::Folder )
    {
        if ( op.target.isEmpty () )
            throw Error{ "名称不能为空。" };
        for ( const auto& entry : a.entries )
        {
            if ( entry.path.compare ( op.target, Qt::CaseInsensitive ) == 0 )
                throw Error{ "压缩包中已有该名称。", op.target };
        }
    }
    if ( op.mode == Edit::Comment )
    {
        if ( a.format != "zip" )
            throw Error{ "仅 ZIP 支持编辑注释。" };
    }
    else if ( op.mode == Edit::Delete )
    {
        if ( op.paths.isEmpty () )
            throw Error{ "请选择要删除的文件。" };
        for ( const auto& path : op.paths )
            a.entry ( path );
        detail::writeNames ( names, compactSelection ( op.paths ) );
        args = QStringList{ "d", "-i@" + names, "--", copy };
    }
    else if ( op.mode == Edit::Rename )
    {
        if ( op.paths.size () != 1 )
            throw Error{ "一次只能重命名一项。" };
        const auto& src = a.entry ( op.paths.first () );
        if ( src.parent () != op.target.section ( '/', 0, -2 ) )
            throw Error{ "重命名不能跨目录。" };
        args = QStringList{
            "rn",
            "--",
            copy,
            QDir::toNativeSeparators ( src.path ),
            QDir::toNativeSeparators ( op.target )
        };
    }
    else
    {
        const auto  root = temp.filePath ( "files" );
        QStringList items;
        if ( op.mode == Edit::Folder )
        {
            detail::ensureDirectory ( root + "/" + op.target );
            cwd = root;
            items << op.target;
        }
        else
        {
            const auto sources = inputList ( op.paths, a.path, extended && op.mode == Edit::Add ? &added : nullptr );
            if ( extended && op.mode == Edit::Add )
            {
                encoder = std::any_of (
                              a.entries.cbegin (),
                              a.entries.cend (),
                              [] ( const Entry& e )
                              {
                                  return !e.folder && zipxEncoder ( e ) == "XZ";
                              }
                          )
                            ? "XZ"
                            : "LZMA";
                cipher  = additionCipher ( a );
                // A document replacement must explicitly preserve its original method and cipher.
                for ( int i : a.children.value ( op.target ) )
                    if ( added.contains ( a.entries.at ( i ).name () ) )
                        throw Error{ "同名项目已存在，请单独替换文档或先改名。", a.entries.at ( i ).path };
            }
            if ( op.target.isEmpty () )
            {
                items = sources;
            }
            else
            {
                if ( !a.entry ( op.target ).folder )
                    throw Error{ "请选择有效的目标文件夹。" };
                cwd = root;
                detail::ensureDirectory ( root + "/" + op.target );
                for ( const auto& f : sources )
                {
                    const auto rel = op.target + "/" + QFileInfo ( f ).fileName ();
                    const auto dst = root + "/" + rel;
                    if ( QFileInfo ( f ).isFile () )
                        copyFile ( f, dst );
                    else
                    {
                        detail::ensureDirectory ( dst );
                        QDirIterator it (
                            f,
                            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden,
                            QDirIterator::Subdirectories
                        );
                        while ( it.hasNext () )
                        {
                            check ();
                            const auto item = it.nextFileInfo ();
                            if ( detail::linked ( item ) )
                                throw Error{ "无法添加链接文件。", item.filePath () };
                            auto d = dst + "/" + QDir ( f ).relativeFilePath ( item.filePath () );
                            if ( item.isDir () )
                                detail::ensureDirectory ( d );
                            else
                                copyFile ( item.filePath (), d );
                        }
                    }
                    items << rel;
                }
            }
        }
        detail::writeNames ( names, items );
        args = QStringList{ "a", "-sse", "-mmt=on" };
        if ( a.format == "zip" )
            args << "-mcu=on";
        if ( !encoder.isEmpty () )
            args << "-mm=" + encoder;
        if ( !cipher.isEmpty () )
            args << "-p" << "-mem=" + cipher;
        args << copy << "@" + names;
    }
    if ( a.zipxParts )
        a.zipxParts->join ( copy, *this );
    const bool        transcode = extended && a.codepage > 0;
    detail::ZipxNames encoding ( a.codepage );
    if ( transcode )
    {
        const auto normalized = a.zipxParts ? temp.filePath ( "utf8.zip" ) : copy;
        encoding.normalize ( a.zipxParts ? copy : a.path, normalized, *this );
        if ( a.zipxParts )
            publish ( normalized, copy, true );
        if ( op.mode == Edit::Rename )
            args.insert ( 1, "-mcu=on" );
    }
    else if ( !a.zipxParts )
        copyFile ( a.path, copy );
    notify ( "正在更新压缩包" );
    if ( op.mode == Edit::Comment )
        detail::setComment ( copy, op.target, op.commentUtf8.value_or ( utf8Comment ) );
    else
        command ( args, password, cwd );
    notify ( "正在校验修改结果" );
    auto checked = copy;
    if ( transcode )
    {
        if ( op.mode == Edit::Rename )
            encoding.restore ( copy, *this, op.paths.first (), op.target );
        else
            encoding.restore ( copy, *this );
        checked = temp.filePath ( "verified.zip" );
        detail::ZipxNames ( a.codepage ).normalize ( copy, checked, *this );
    }
    if ( verifyChanges || extended )
        command ( { "t", "--", copy }, password );
    const auto candidate = list ( checked, password, a.readCodepage () );
    if ( extended )
        verifyZipx ( a, candidate, op, member, added, cipher );
    QString staged;
    if ( a.zipxParts )
    {
        staged = a.zipxParts->stage ( copy, *this );
        command ( { "t", "--", staged }, password );
    }
    if ( beforeCommit )
        beforeCommit ( candidate );
    detail::unchanged ( a );
    notify ( "正在保存修改", 100 );
    if ( a.zipxParts )
        a.zipxParts->commit ( staged, *this );
    else
    {
#ifdef Q_OS_LINUX
        if ( extended && !QFile::setPermissions ( copy, QFileInfo ( a.path ).permissions () ) )
            throw Error{ "无法保留 ZIPX 文件权限。", a.path };
#endif
        if ( copyZone )
            detail::copyOrigin ( a.path, copy );
        publish ( copy, a.path, true );
    }
}

Digest Engine::hash ( const QString& file )
{
    return fileDigest ( file, false );
}
QList<MemberDigest> Engine::fileDigests ( const QStringList& files )
{
    QList<MemberDigest> rows;
    rows.reserve ( files.size () );
    for ( const auto& path : files )
    {
        check ();
        QFileInfo info ( path );
        if ( !info.isFile () )
            throw Error{ "请选择普通文件。", path };
        const auto size   = info.size ();
        const auto time   = info.lastModified ();
        auto       values = fileDigest ( path, true );
        info.refresh ();
        if ( !info.isFile () || info.size () != size || info.lastModified () != time )
            throw Error{ "文件在计算校验和时发生变化，请再试一次。", path };
        rows.append ( { info.absoluteFilePath (), size, std::move ( values ) } );
    }
    return rows;
}
Digest Engine::fileDigest ( const QString& file, bool member )
{
    QFile input ( file );
    if ( !input.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法读取文件。", input.errorString () };
    // Keep the local file/CLI SHA-512 result. The member list displays SHA-1 instead.
    QCryptographicHash sha256 ( QCryptographicHash::Sha256 ),
        extra ( member ? QCryptographicHash::Sha1 : QCryptographicHash::Sha512 ), md5 ( QCryptographicHash::Md5 );
    quint32      crc = 0;
    QByteArray   bytes ( 1024 * 1024, Qt::Uninitialized );
    const qint64 size  = std::max ( qint64 ( 1 ), input.size () );
    int          shown = -1;
    while ( !input.atEnd () )
    {
        check ();
        const auto n = input.read ( bytes.data (), bytes.size () );
        if ( n <= 0 )
            throw Error{ "读取文件失败。", input.errorString () };
        auto buf = QByteArrayView ( bytes.data (), n );
        crc      = libdeflate_crc32 ( crc, buf.data (), size_t ( n ) );
        sha256.addData ( buf );
        extra.addData ( buf );
        md5.addData ( buf );
        const int percent = int ( input.pos () * 100.0 / size );
        if ( percent != shown )
        {
            notify ( "正在计算校验值", percent );
            shown = percent;
        }
    }
    return {
        QString::asprintf ( "%08X", unsigned ( crc ) ),
        QString::fromLatin1 ( sha256.result ().toHex () ),
        member ? QString{} : QString::fromLatin1 ( extra.result ().toHex () ),
        QString::fromLatin1 ( md5.result ().toHex () ),
        member ? QString::fromLatin1 ( extra.result ().toHex () ) : QString{}
    };
}

} // namespace az
