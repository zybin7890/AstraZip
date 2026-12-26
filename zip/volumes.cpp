#include "archive.h"
#include "zip_index.h"

#include <algorithm>
#include <QFile>
#include <QtEndian>
#include <vector>

namespace az::detail
{
namespace
{
// PKWARE APPNOTE 8.3–8.5. Only the seekable, single-disk output of the
// bundled compressor enters this pass. Copy packed data without re-encoding.
quint16 u16 ( const uchar* p )
{
    return qFromLittleEndian<quint16> ( p );
}
quint32 u32 ( const uchar* p )
{
    return qFromLittleEndian<quint32> ( p );
}
quint64 u64 ( const uchar* p )
{
    return qFromLittleEndian<quint64> ( p );
}
void put16 ( char* p, quint16 v )
{
    qToLittleEndian ( v, p );
}
void put32 ( char* p, quint32 v )
{
    qToLittleEndian ( v, p );
}
void put64 ( char* p, quint64 v )
{
    qToLittleEndian ( v, p );
}
[[noreturn]] void badZip ()
{
    throw Error{ "新 ZIP 的目录结构不适合分卷，未写入目标文件。" };
}

struct Part
{
    quint64 local;
    quint32 rewritten = 0;
    int     wideAt    = 0;
    quint16 disk      = 0;
};
Part location ( const uchar* c )
{
    if ( u16 ( c + 34 ) != 0 )
        badZip ();
    const auto offset = u32 ( c + 42 );
    if ( offset != UINT32_MAX )
        return { offset };
    // Zip64 includes only the quantities whose legacy fields overflowed.
    int i = 46 + u16 ( c + 28 ), end = i + u16 ( c + 30 );
    while ( i + 4 <= end )
    {
        const int n = u16 ( c + i + 2 );
        if ( i + 4 + n > end )
            badZip ();
        if ( u16 ( c + i ) == 1 )
        {
            const int start = i + 4 + 8 * ( u32 ( c + 24 ) == UINT32_MAX ) + 8 * ( u32 ( c + 20 ) == UINT32_MAX );
            if ( start + 8 > i + 4 + n )
                badZip ();
            return { u64 ( c + start ), 0, start };
        }
        i += 4 + n;
    }
    badZip ();
}
class Writer
{
    QFile         file;
    QString       base;
    qint64        limit;
    const Engine& engine;
    void          finish ()
    {
        if ( !file.flush () )
            throw Error{ "无法写入 ZIP 分卷。", file.errorString () };
        file.close ();
    }
    void next ()
    {
        if ( file.isOpen () )
            finish ();
        if ( names.size () >= UINT16_MAX )
            throw Error{ "分卷数量过多，请增大分卷大小。" };
        const auto path = base + QString ( ".z%1" ).arg ( names.size () + 1, 2, 10, QChar ( '0' ) );
        file.setFileName ( path );
        if ( !file.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
            throw Error{ "无法创建 ZIP 分卷。", file.errorString () };
        names << path;
        records = 0;
    }

public:
    QStringList names;
    quint64     records = 0;
    Writer ( QString path, qint64 capacity, const Engine& e )
        : base ( std::move ( path ) )
        , limit ( capacity )
        , engine ( e )
    {
        next ();
    }
    quint16 disk () const
    {
        return quint16 ( names.size () - 1 );
    }
    quint32 offset () const
    {
        return quint32 ( file.pos () );
    }
    void room ( qint64 size )
    {
        if ( size > limit )
            throw Error{ "ZIP 文件头大于单卷容量，请增大分卷大小。" };
        if ( file.pos () + size > limit )
            next ();
    }
    void bytes ( const void* data, qint64 n )
    {
        auto p = static_cast<const char*> ( data );
        while ( n )
        {
            if ( engine.cancelled && engine.cancelled () )
                throw Error{ "已取消。", {}, Error::Cancelled };
            room ( 1 );
            auto count = std::min ( { n, limit - file.pos (), qint64 ( 2 * 1024 * 1024 ) } );
            if ( file.write ( p, count ) != count )
                throw Error{ "无法写入 ZIP 分卷。", file.errorString () };
            p += count;
            n -= count;
        }
    }
    QStringList close ()
    {
        finish ();
        if ( !QFile::rename ( names.last (), base + ".zip" ) )
            throw Error{ "无法保存 ZIP 最后一卷。" };
        names.last () = base + ".zip";
        return names;
    }
};
} // namespace
QStringList splitZip ( const QString& source, const QString& base, qint64 limit, const Engine& engine )
{
    QFile input ( source );
    if ( limit < 65536 || limit > UINT32_MAX )
        throw Error{ "ZIP 分卷大小应在 64 KiB 至 4 GiB 减 1 字节之间。" };
    if ( !input.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法读取新建的 ZIP。", input.errorString () };
    if ( input.size () <= limit )
        return { source };
    const auto data = input.map ( 0, input.size () );
    if ( !data )
        throw Error{ "无法映射新建的 ZIP。", input.errorString () };
    az_directory dir{};
    if ( az_directory_read ( data, size_t ( input.size () ), &dir ) != AZ_OK || !dir.count || dir.count > 1'000'000 )
        badZip ();
    std::vector<Part> members;
    members.reserve ( size_t ( dir.count ) );
    auto centralSize = [ & ] ( quint64 pos )
    {
        if ( pos > dir.end || dir.end - pos < 46 || u32 ( data + pos ) != 0x02014b50 )
            badZip ();
        const auto c = data + pos;
        const int  n = 46 + u16 ( c + 28 ) + u16 ( c + 30 ) + u16 ( c + 32 );
        if ( quint64 ( n ) > dir.end - pos )
            badZip ();
        return n;
    };
    quint64 pos = dir.begin;
    for ( quint64 i = 0; i < dir.count; ++i )
    {
        int  n    = centralSize ( pos );
        auto part = location ( data + pos );
        if ( part.local >= dir.begin || ( !i && part.local != 0 ) || ( i && part.local <= members.back ().local ) )
            badZip ();
        members.push_back ( part );
        pos += n;
    }
    if ( pos != dir.end )
        badZip ();
    Writer out ( base, limit, engine );
    out.bytes ( "PK\x07\x08", 4 );
    for ( size_t i = 0; i < members.size (); ++i )
    {
        auto&         m     = members[ i ];
        const quint64 end   = ( i + 1 < members.size () ? members[ i + 1 ].local : dir.begin );
        const auto    local = data + m.local;
        if ( end - m.local < 30 || u32 ( local ) != 0x04034b50 )
            badZip ();
        const int length = 30 + u16 ( local + 26 ) + u16 ( local + 28 );
        if ( quint64 ( length ) > end - m.local )
            badZip ();
        // Keep each local header intact. Only its payload may cross disks.
        out.room ( length );
        m.disk      = out.disk ();
        m.rewritten = out.offset ();
        out.bytes ( local, qint64 ( end - m.local ) );
    }
    quint16 dirDisk   = 0;
    quint32 dirOffset = 0;
    pos               = dir.begin;
    for ( const Part& m : members )
    {
        const auto n = centralSize ( pos );
        out.room ( n );
        if ( pos == dir.begin )
        {
            dirDisk   = out.disk ();
            dirOffset = out.offset ();
        }
        QByteArray record ( reinterpret_cast<const char*> ( data + pos ), n );
        put16 ( record.data () + 34, m.disk );
        if ( m.wideAt )
            put64 ( record.data () + m.wideAt, m.rewritten );
        else
            put32 ( record.data () + 42, m.rewritten );
        out.bytes ( record.constData (), n );
        ++out.records;
        pos += n;
    }
    // Place ZIP64 EOCD, its locator, classic EOCD and the comment together.
    auto tailSize = quint64 ( input.size () ) - dir.end;
    if ( tailSize > 65535 + 98 || ( dir.eocd != dir.end && dir.eocd != dir.end + 76 ) )
        badZip ();
    out.room ( qint64 ( tailSize ) );
    QByteArray tail ( reinterpret_cast<const char*> ( data + dir.end ), qsizetype ( tailSize ) );
    char*      end = tail.data ();
    if ( dir.eocd != dir.end )
    {
        put32 ( end + 16, out.disk () );
        put32 ( end + 20, dirDisk );
        put64 ( end + 24, out.records );
        put64 ( end + 48, dirOffset );
        put32 ( end + 60, out.disk () );
        put64 ( end + 64, out.offset () );
        put32 ( end + 72, out.disk () + 1 );
        end += 76;
    }
    put16 ( end + 4, out.disk () );
    put16 ( end + 6, dirDisk );
    put16 ( end + 8, quint16 ( std::min<quint64> ( out.records, UINT16_MAX ) ) );
    put32 ( end + 16, dirOffset );
    out.bytes ( tail.constData (), tail.size () );
    return out.close ();
}
} // namespace az::detail
