#include "archive.h"

#include <algorithm>
#include <libdeflate.h>
#include <limits>
#include <QDir>
#include <QFile>
#include <QtEndian>

namespace az
{
namespace
{
constexpr quint32   localId = 0x04034b50, centralId = 0x02014b50, descriptorId = 0x08074b50;
constexpr quint32   endId = 0x06054b50, end64Id = 0x06064b50, locatorId = 0x07064b50;
constexpr qsizetype block = 1024 * 1024;

quint16 word ( const char* p )
{
    return qFromLittleEndian<quint16> ( p );
}
quint32 dword ( const char* p )
{
    return qFromLittleEndian<quint32> ( p );
}
quint64 qword ( const char* p )
{
    return qFromLittleEndian<quint64> ( p );
}
template <class T>
void put ( QByteArray& b, T n )
{
    n = qToLittleEndian ( n );
    b.append ( reinterpret_cast<const char*> ( &n ), sizeof ( n ) );
}
void put16 ( QByteArray& b, quint16 n )
{
    put ( b, n );
}
void put32 ( QByteArray& b, quint32 n )
{
    put ( b, n );
}
void put64 ( QByteArray& b, quint64 n )
{
    put ( b, n );
}

struct Member
{
    quint16    flags, method;
    quint32    modified, crc;
    quint64    size, packed;
    QByteArray name, metadata;
    QString    path;
    bool       folder = false, wide = false;

    // Rebuild both headers from verified lengths. No unresolved descriptor
    // survives into the result. Preserve DOS and extended timestamps only.
    QByteArray header ( bool central, quint64 offset ) const
    {
        const bool largeOffset = central && offset >= UINT32_MAX;
        QByteArray extra;
        if ( wide || largeOffset )
        {
            put16 ( extra, 1 );
            put16 ( extra, ( wide ? 16 : 0 ) + ( largeOffset ? 8 : 0 ) );
            if ( wide )
            {
                put64 ( extra, size );
                put64 ( extra, packed );
            }
            if ( largeOffset )
                put64 ( extra, offset );
        }
        if ( extra.size () + metadata.size () <= UINT16_MAX )
            extra += metadata;
        QByteArray    result;
        const quint16 version = wide || largeOffset ? 45 : 20;
        put32 ( result, central ? centralId : localId );
        if ( central )
            put16 ( result, version );
        put16 ( result, version );
        put16 ( result, flags & ~8u );
        put16 ( result, method );
        put32 ( result, modified );
        put32 ( result, crc );
        put32 ( result, wide ? UINT32_MAX : quint32 ( packed ) );
        put32 ( result, wide ? UINT32_MAX : quint32 ( size ) );
        put16 ( result, quint16 ( name.size () ) );
        put16 ( result, quint16 ( extra.size () ) );
        if ( central )
        {
            put16 ( result, 0 );
            put16 ( result, 0 );
            put16 ( result, 0 );
            put32 ( result, folder ? 16 : 32 );
            put32 ( result, largeOffset ? UINT32_MAX : quint32 ( offset ) );
        }
        result += name;
        result += extra;
        return result;
    }
};

QByteArray footer ( quint64 count, quint64 bytes, quint64 start, bool wide )
{
    QByteArray end;
    if ( wide || count >= UINT16_MAX || start >= UINT32_MAX || bytes >= UINT32_MAX )
    {
        put32 ( end, end64Id );
        put64 ( end, 44 );
        put16 ( end, 45 );
        put16 ( end, 45 );
        put32 ( end, 0 );
        put32 ( end, 0 );
        put64 ( end, count );
        put64 ( end, count );
        put64 ( end, bytes );
        put64 ( end, start );
        put32 ( end, locatorId );
        put32 ( end, 0 );
        put64 ( end, start + bytes );
        put32 ( end, 1 );
    }
    put32 ( end, endId );
    put32 ( end, 0 );
    const auto n = quint16 ( std::min<quint64> ( UINT16_MAX, count ) );
    put16 ( end, n );
    put16 ( end, n );
    put32 ( end, quint32 ( std::min<quint64> ( UINT32_MAX, bytes ) ) );
    put32 ( end, quint32 ( std::min<quint64> ( UINT32_MAX, start ) ) );
    put16 ( end, 0 );
    return end;
}

[[noreturn]] void encrypted ()
{
    throw Error{ "无法修复加密 ZIP，原压缩包未更改。" };
}

bool extras ( Member& e, QByteArrayView data )
{
    const bool declared64 = e.size == UINT32_MAX || e.packed == UINT32_MAX;
    while ( data.size () >= 4 )
    {
        const auto type = word ( data.data () ), len = word ( data.data () + 2 );
        if ( len > data.size () - 4 )
            return false;
        const char* p = data.data () + 4;
        if ( type == 0x9901 || type == 0x0017 )
            encrypted ();
        if ( type == 1 )
        {
            if ( e.wide || len != 16 )
                return false;
            e.wide   = true;
            e.size   = qword ( p );
            e.packed = qword ( p + 8 );
        }
        else if ( type == 0x5455 || type == 0x000a )
        {
            e.metadata.append ( data.data (), len + 4 );
        }
        else if (
            type == 0x7075 && len > 5 && p[ 0 ] == 1
            && dword ( p + 1 ) == libdeflate_crc32 ( 0, e.name.constData (), size_t ( e.name.size () ) )
        )
        {
            e.name = QByteArray ( p + 5, len - 5 );
            e.flags |= 0x800;
        }
        data = data.sliced ( len + 4 );
    }
    return data.isEmpty () && ( !declared64 || e.wide );
}

// APPNOTE 4.3.9. A descriptor may have no signature. Never use a naked
// PK marker as the next member: the preceding compressed length must equal
// its exact distance from the local data start, with the correct field width.
bool matchWidth ( Member& e, QByteArrayView data, qsizetype end, QString& issue, bool wide )
{
    const int width = wide ? 20 : 12;
    if ( end < width )
        return false;
    const qsizetype at     = end - width;
    const char*     p      = data.data () + at;
    const auto      packed = wide ? qword ( p + 4 ) : dword ( p + 4 );
    const auto      size   = wide ? qword ( p + 12 ) : dword ( p + 8 );
    if ( packed != quint64 ( at ) && ( at < 4 || packed != quint64 ( at - 4 ) || dword ( p - 4 ) != descriptorId ) )
        return false;
    if ( !e.method && packed != size )
        return false;
    const auto crc = dword ( p );
    if ( ( e.crc && e.crc != crc ) || ( e.size && e.size != size ) || ( e.packed && e.packed != packed ) )
        issue = "数据描述符与本地文件头不符";
    e.size   = size;
    e.packed = packed;
    e.crc    = crc;
    e.wide   = wide;
    return true;
}

bool matchDescriptor ( Member& e, QByteArrayView data, qsizetype end, QString& issue )
{
    // Some streaming writers do not know they will need 64-bit lengths until
    // the data has been written. In that case the local size fields are zero.
    return matchWidth ( e, data, end, issue, e.wide )
        || ( !e.wide && !e.size && !e.packed && matchWidth ( e, data, end, issue, true ) );
}

bool isDirectoryRecord ( quint32 sig )
{
    return sig == centralId || sig == endId || sig == end64Id;
}

qsizetype descriptor ( Member& e, QByteArrayView data, const Engine& engine, QString& issue )
{
    const qsizetype minimum   = e.wide ? 20 : 12;
    qsizetype       signedEnd = -1;
    for ( qsizetype base = 0; base < data.size (); )
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const auto count  = std::min ( block, data.size () - base );
        const auto window = data.sliced ( base, count );
        for ( qsizetype pos = window.indexOf ( 'P' ); pos >= 0; pos = window.indexOf ( 'P', pos + 1 ) )
        {
            const auto next = base + pos;
            const auto left = data.size () - next;
            if ( left < 4 )
            {
                if ( QByteArrayView ( "PK\x03\x04", 4 ).startsWith ( data.sliced ( next ) )
                     || QByteArrayView ( "PK\x01\x02", 4 ).startsWith ( data.sliced ( next ) ) )
                {
                    if ( matchDescriptor ( e, data, next, issue ) )
                        return next;
                }
                continue;
            }
            const auto sig = dword ( data.data () + next );
            if ( ( sig == localId || isDirectoryRecord ( sig ) ) && next >= minimum
                 && matchDescriptor ( e, data, next, issue ) )
                return next;
            // Prefer the complete next-header/EOF boundary. A valid signed
            // trailer can also survive before an otherwise unrecognizable tail.
            if ( sig == descriptorId && signedEnd < 0 )
            {
                if ( !e.wide && left >= 16 && dword ( data.data () + next + 8 ) == quint64 ( next ) )
                    signedEnd = next + 16;
                if ( left >= 24 && qword ( data.data () + next + 8 ) == quint64 ( next ) )
                    signedEnd = next + 24;
            }
        }
        base += count;
    }
    if ( matchDescriptor ( e, data, data.size (), issue ) )
        return data.size ();
    return signedEnd >= 0 && matchDescriptor ( e, data, signedEnd, issue ) ? signedEnd : -1;
}

// Reject duplicate names, file/directory conflicts and non-portable paths.
// The final archive is also reopened through the same checks as any input.
struct Paths
{
    struct Node
    {
        QString spelling;
        bool    dir, explicitEntry;
    };
    QHash<QString, Node> nodes;
    bool                 add ( const Member& e )
    {
        QString        current = e.path;
        bool           leaf    = true;
        QList<QString> pending;
        while ( !current.isEmpty () )
        {
            const auto key = current.normalized ( QString::NormalizationForm_C ).toCaseFolded ();
            auto       it  = nodes.find ( key );
            if ( it != nodes.end () )
            {
                if ( it->spelling != current || !it->dir || ( leaf && ( !e.folder || it->explicitEntry ) ) )
                    return false;
                if ( leaf )
                    it->explicitEntry = true;
                break;
            }
            pending.append ( current );
            current = current.section ( '/', 0, -2 );
            leaf    = false;
        }
        for ( auto& s : pending )
        {
            const auto key           = s.normalized ( QString::NormalizationForm_C ).toCaseFolded ();
            const bool explicitEntry = s == e.path;
            nodes.insert ( key, { s, !explicitEntry || e.folder, explicitEntry } );
        }
        return true;
    }
};
} // namespace

QString RepairReport::summary () const
{
    QString result = QString ( "已恢复 %1 项，已跳过 %2 项。" ).arg ( recovered ).arg ( skipped );
    if ( unknownTail )
        result += "\n其余数据的记录边界不完整，无法确定剩余项目数。";
    if ( !issues.isEmpty () )
        result += "\n\n" + issues.join ( '\n' );
    if ( skipped > issues.size () )
        result += QString ( "\n另有 %1 项未列出。" ).arg ( skipped - issues.size () );
    return result;
}

RepairReport Engine::repair ( const QString& source, const QString& destination )
{
    check ();
    const QFileInfo src ( source ), dst ( destination );
    if ( !src.isFile () || detail::linked ( src ) || src.size () < 4 )
        throw Error{ "请选择普通 ZIP 文件。", source };
    if ( !validPath ( dst.fileName () ) || dst.exists () || detail::linked ( dst ) )
        throw Error{ "请指定尚不存在的新文件，不能覆盖源文件或现有文件。", destination };
    const auto initialTime = src.lastModified ();
    const auto length      = src.size ();
    QFile      input ( src.absoluteFilePath () );
    if ( length > std::numeric_limits<qsizetype>::max () || !input.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法打开压缩文件。", source };
    auto* mapped = input.map ( 0, length );
    if ( !mapped )
        throw Error{ "无法读取压缩文件。", input.errorString () };
    QByteArrayView data ( reinterpret_cast<const char*> ( mapped ), qsizetype ( length ) );
    if ( dword ( data.data () ) != localId )
        throw Error{ "未找到 ZIP 本地文件头。仅支持从首条记录开始的单卷 ZIP。" };
    detail::ensureDirectory ( dst.absolutePath () );
    QTemporaryDir temp ( dst.absolutePath () + "/.astrazip-fix-XXXXXX" );
    if ( !temp.isValid () )
        throw Error{ "无法建立修复目录。" };
    QFile file ( temp.filePath ( "repaired.zip" ) );
    if ( !file.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
        throw Error{ "无法新建修复文件。" };
    auto write = [ & ] ( QByteArrayView bytes )
    {
        while ( !bytes.isEmpty () )
        {
            check ();
            const auto n = std::min ( block, bytes.size () );
            if ( file.write ( bytes.data (), n ) != n )
                throw Error{ "写入修复文件失败。", file.errorString () };
            bytes = bytes.sliced ( n );
        }
    };
    RepairReport result;
    auto         skip = [ & ] ( QString name, const QString& why )
    {
        ++result.skipped;
        if ( result.issues.size () < 5 )
        {
            if ( name.isEmpty () || name.contains ( '\n' ) || name.contains ( '\r' ) )
                name = QString ( "第 %1 项" ).arg ( result.recovered + result.skipped );
            result.issues.append ( name.left ( 100 ) + "  ·  " + why );
        }
    };
    Engine verifier;
    verifier.memoryMiB = memoryMiB;
    verifier.cancelled = cancelled;
    Paths      paths;
    QByteArray central;
    bool       wide = false;
    int        last = -1;
    while ( !data.isEmpty () )
    {
        check ();
        const int progress = int ( 95.0 * double ( length - data.size () ) / double ( length ) );
        if ( last != progress )
            notify ( "正在校验 ZIP 记录", last = progress );
        if ( data.size () < 4 || dword ( data.data () ) != localId )
        {
            result.unknownTail = data.size () < 4 || !isDirectoryRecord ( dword ( data.data () ) );
            break;
        }
        if ( result.recovered + result.skipped >= 1'000'000 )
            throw Error{ "压缩包中的记录数量过多。" };
        const char* p = data.data ();
        if ( data.size () < 30 )
        {
            skip ( {}, "本地文件头被截断" );
            break;
        }
        const auto namesize = word ( p + 26 ), extrasize = word ( p + 28 );
        if ( data.size () < 30 + namesize + extrasize )
        {
            skip ( {}, "文件名或扩展字段被截断" );
            break;
        }
        Member
            e{ word ( p + 6 ), word ( p + 8 ), dword ( p + 10 ), dword ( p + 14 ), dword ( p + 22 ), dword ( p + 18 ) };
        if ( ( e.flags & 0x2041 ) || e.method == 99 )
            encrypted ();
        e.name = QByteArray ( p + 30, namesize );
        if ( !extras ( e, data.sliced ( 30 + namesize, extrasize ) ) )
        {
            skip ( {}, "无效的 ZIP 扩展字段" );
            result.unknownTail = true;
            break;
        }
        data   = data.sliced ( 30 + namesize + extrasize );
        e.path = ( e.flags & 0x800 ) ? QString::fromUtf8 ( e.name ) : QString::fromLocal8Bit ( e.name );
        e.path.replace ( '\\', '/' );
        e.folder = e.path.endsWith ( '/' );
        if ( e.folder )
            e.path.chop ( 1 );
        QString   issue;
        qsizetype next = 0;
        if ( e.flags & 8 )
        {
            next = descriptor ( e, data, *this, issue );
            if ( next < 0 )
            {
                skip ( e.path, "数据描述符缺失或不完整" );
                result.unknownTail = true;
                break;
            }
        }
        else
        {
            if ( e.packed > quint64 ( data.size () ) )
            {
                skip ( e.path, "文件内容被截断" );
                break;
            }
            next = qsizetype ( e.packed );
        }
        if ( ( e.flags & ~0x080e ) || ( e.method != 0 && e.method != 8 ) )
            issue = "不支持此压缩方法或标志";
        else if ( e.size > quint64 ( INT64_MAX ) || ( !e.method && e.packed != e.size ) || ( e.folder && e.size ) )
            issue = "文件长度不符";
        else if ( !validPath ( e.path ) || ( ( e.flags & 0x800 ) && !e.name.isValidUtf8 () ) )
            issue = "文件名不安全或编码无效";
        const auto payload = data.first ( qsizetype ( e.packed ) );
        if ( issue.isEmpty () )
        {
            try
            {
                detail::verifyZipPayload ( payload, e.method == 8, qint64 ( e.size ), e.crc, e.path, verifier );
            }
            catch ( const Error& err )
            {
                if ( err.type == Error::Cancelled )
                    throw;
                issue = err.message;
            }
        }
        if ( issue.isEmpty () && !paths.add ( e ) )
            issue = "重名或目录路径冲突";
        if ( issue.isEmpty () )
        {
            const auto offset = quint64 ( file.pos () );
            central += e.header ( true, offset );
            if ( central.size () > 128 * block )
                throw Error{ "压缩目录过大。" };
            write ( e.header ( false, offset ) );
            write ( payload );
            wide |= e.wide;
            ++result.recovered;
        }
        else
            skip ( e.path, issue );
        data = data.sliced ( next );
    }
    if ( !result.recovered )
        throw Error{ "未找到可通过校验的完整 ZIP 项目。\n" + result.summary () };
    notify ( "正在重建 ZIP 目录", 96 );
    const auto start = quint64 ( file.pos () );
    write ( central );
    write ( footer ( result.recovered, quint64 ( central.size () ), start, wide ) );
    file.close ();
    if ( file.error () != QFile::NoError )
        throw Error{ "无法保存修复文件。", file.errorString () };
    auto       repaired = open ( file.fileName () );
    const auto count    = std::count_if (
        repaired.entries.cbegin (),
        repaired.entries.cend (),
        [] ( const Entry& e )
        {
            return !e.synthetic;
        }
    );
    if ( count != result.recovered || repaired.format != "zip" || repaired.encrypted )
        throw Error{ "重建的压缩目录与已校验项目不符。" };
    test ( repaired );
    const QFileInfo current ( src.absoluteFilePath () );
    if ( !current.isFile () || current.size () != length || current.lastModified () != initialTime )
        throw Error{ "压缩包已更改，请重新打开。" };
    if ( copyZone )
        detail::copyOrigin ( src.absoluteFilePath (), file.fileName () );
    check ();
    if ( QFileInfo::exists ( dst.absoluteFilePath () ) || detail::linked ( QFileInfo ( dst.absoluteFilePath () ) )
         || !file.rename ( dst.absoluteFilePath () ) )
        throw Error{ "无法保存修复文件，现有文件未被覆盖。", dst.absoluteFilePath () };
    return result;
}

} // namespace az
