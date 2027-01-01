// Read-only UDF 1.02 data discs. OSTA UDF 1.02 sections 2.2 and 2.3,
// ECMA-167 parts 3 and 4. All logical blocks are 2048 bytes.
#include "iso_writer.h"

#include <algorithm>
#include <cstring>
#include <utility>
#include <QFile>
#include <QtEndian>

namespace az::detail
{
namespace
{
constexpr quint32 sector = 2048, partition = 257;
constexpr quint32 maxExtent = 0x3ffff800; // 30 bits, rounded down to a complete block
constexpr quint32 footerBlocks = 257;
constexpr quint16 revision = 0x0102;

quint64 blocks ( quint64 size )
{
    return ( size + sector - 1 ) / sector;
}

void u16 ( char* p, quint16 x )
{
    qToLittleEndian ( x, p );
}

void u32 ( char* p, quint32 x )
{
    qToLittleEndian ( x, p );
}

void u64 ( char* p, quint64 x )
{
    qToLittleEndian ( x, p );
}

void checkedWrite ( QFile& f, const QByteArray& data )
{
    if ( f.write ( data ) != data.size () )
        throw Error{ "写入 UDF 数据光盘失败。", f.errorString () };
}

void tag ( char* p, quint16 id, quint32 location, int length )
{
    u16 ( p, id );
    u16 ( p + 2, 2 );
    u16 ( p + 6, 1 );
    quint16 crc = 0;
    for ( int i = 16; i < length; ++i )
    {
        crc ^= quint16 ( quint8 ( p[i] ) ) << 8;
        for ( int bit = 0; bit < 8; ++bit )
            crc = quint16 ( ( crc << 1 ) ^ ( crc & 0x8000 ? 0x1021 : 0 ) );
    }
    u16 ( p + 8, crc );
    u16 ( p + 10, quint16 ( length - 16 ) );
    u32 ( p + 12, location );
    quint8 sum = 0;
    for ( int i = 0; i < 16; ++i )
        if ( i != 4 )
            sum += quint8 ( p[i] );
    p[4] = char ( sum );
}

void date ( char* p, const QDateTime& utc )
{
    if ( !utc.isValid () || utc.date ().year () < 1 || utc.date ().year () > 9999 )
        throw Error{ "无法在 UDF 中表示此修改日期。" };
    u16 ( p, 0x1000 );
    u16 ( p + 2, quint16 ( utc.date ().year () ) );
    p[4] = char ( utc.date ().month () );
    p[5] = char ( utc.date ().day () );
    p[6] = char ( utc.time ().hour () );
    p[7] = char ( utc.time ().minute () );
    p[8] = char ( utc.time ().second () );
    p[9] = char ( utc.time ().msec () / 10 );
    p[10] = char ( utc.time ().msec () % 10 * 10 );
}

void charset ( char* p )
{
    std::memcpy ( p + 1, "OSTA Compressed Unicode", 23 );
}

void text ( char* p, int length, const QByteArray& value )
{
    p[0] = 8;
    std::memcpy ( p + 1, value.constData (), size_t ( value.size () ) );
    p[length - 1] = char ( value.size () + 1 );
}

void implementation ( char* p )
{
    std::memcpy ( p + 1, "*AstraZip", 9 );
#ifdef Q_OS_WIN
    p[24] = 6;
#else
    p[24] = 4;
    p[25] = 5;
#endif
}

void domain ( char* p )
{
    std::memcpy ( p + 1, "*OSTA UDF Compliant", 19 );
    u16 ( p + 24, revision );
    p[26] = 2; // Soft write-protected.
}

void anchor ( QFile& out, quint32 block )
{
    QByteArray buf ( sector, 0 );
    auto* p = buf.data ();
    u32 ( p + 16, 16 * sector );
    u32 ( p + 20, 32 );
    u32 ( p + 24, 16 * sector );
    u32 ( p + 28, 48 );
    tag ( p, 2, block, 512 );
    checkedWrite ( out, buf );
}

QByteArray identifier ( QStringView name )
{
    bool wide = false;
    for ( QChar c : name )
    {
        if ( c.isSurrogate () || c.unicode () == 0xfffe || c.unicode () == 0xffff )
            throw Error{ "此名称含有 UDF 1.02 无法表示的字符，请改用 ZIP 或 7Z。", name.toString () };
        wide |= c.unicode () > 255;
    }
    if ( name.size () > ( wide ? 127 : 254 ) )
        throw Error{ "光盘文件名过长，请缩短名称，或改用 ZIP 或 7Z。", name.toString () };
    if ( !wide )
        return QByteArray ( 1, 8 ) + name.toLatin1 ();
    QByteArray bytes ( 1 + 2 * name.size (), Qt::Uninitialized );
    auto* p = bytes.data ();
    *p++ = 16;
    for ( QChar c : name )
    {
        qToBigEndian ( quint16 ( c.unicode () ), p );
        p += 2;
    }
    return bytes;
}

struct Entry
{
    QByteArray id;
    QList<int> children;
    QDateTime modified;
    quint64 size = 0;
    quint32 block = 0, start = 0;
    quint16 links = 1;
    int parent = 0;
    bool folder = true;
};

constexpr int fidSize ( qsizetype length )
{
    return ( 38 + int ( length ) + 3 ) & ~3;
}

quint32 uid ( int index )
{
    return index == 0 ? 0 : quint32 ( index ) + 15;
}

struct Volume
{
    QFile& file;
    const Engine& engine;
    QList<Entry> nodes;
    const QDateTime created = QDateTime::currentDateTimeUtc ();
    quint32 directories = 1, length = 2; // File set descriptor + terminator.
    const QByteArray label = "ASTRAZIP";

    void check () const
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
    }

    quint32 allocate ( quint64 n )
    {
        const quint32 first = length;
        if ( n + length + partition + footerBlocks > UINT32_MAX )
            throw Error{ "文件总量超出了 UDF 光盘容量。" };
        length += quint32 ( n );
        return first;
    }

    quint32 layout ( const QList<IsoEntry>& items )
    {
        nodes.reserve ( items.size () + 1 );
        Entry root;
        root.modified = created;
        nodes.append ( root );
        QHash<QString, int> parents;
        parents.insert ( {}, 0 );
        for ( const auto& item : items )
        {
            check ();
            const auto slash = item.path.lastIndexOf ( '/' );
            Entry e;
            e.parent = slash < 0 ? 0 : parents.value ( item.path.left ( slash ), -1 );
            if ( e.parent < 0 )
                throw Error{ "UDF 缺少上级目录。", item.path };
            e.id = identifier ( QStringView ( item.path ).mid ( slash + 1 ) );
            e.folder = item.folder;
            e.size = item.size;
            e.modified = item.modified;
            const auto index = int ( nodes.size () );
            auto& parent = nodes[ e.parent ];
            if ( e.folder )
            {
                if ( parent.links == UINT16_MAX )
                    throw Error{ "此文件夹包含过多子目录。", item.path };
                ++parent.links;
                ++directories;
                parents.insert ( item.path, index );
            }
            parent.children.append ( index );
            nodes.append ( std::move ( e ) );
        }

        for ( auto& e : nodes )
        {
            if ( e.folder )
            {
                e.size = fidSize ( 0 ); // The first identifier always names the parent.
                for ( int child : std::as_const ( e.children ) )
                    e.size += fidSize ( nodes.at ( child ).id.size () );
            }
            // The first entry holds 234 short allocation descriptors. If
            // necessary its last slot points to an allocation extent block.
            const auto count = e.size ? 1 + ( e.size - 1 ) / maxExtent : 0;
            const auto extra = count > 234 ? ( count - 234 + 251 ) / 252 : 0;
            e.block = allocate ( 1 + extra );
        }
        for ( auto& e : nodes )
            if ( e.folder )
                e.start = allocate ( blocks ( e.size ) );
        const auto first = length;
        for ( auto& e : nodes )
            if ( !e.folder )
                e.start = allocate ( blocks ( e.size ) );
        return first;
    }

    // Volume descriptors use absolute sectors. File descriptors and file
    // identifiers below are relative to the start of partition zero.
    void descriptors ()
    {
        QByteArray headers ( 256 * sector, 0 );
        auto* base = headers.data ();
        for ( auto name : { "BEA01", "NSR02", "TEA01" } )
        {
            const int block = name[0] == 'B' ? 16 : name[0] == 'N' ? 17 : 18;
            auto* p = base + block * sector;
            std::memcpy ( p + 1, name, 5 );
            p[6] = 1;
        }
        for ( quint32 seq : { 32u, 48u } )
        {
            auto* p = base + seq * sector;
            u32 ( p + 16, 1 );
            text ( p + 24, 32, label );
            u16 ( p + 56, 1 );
            u16 ( p + 58, 1 );
            u16 ( p + 60, 2 );
            u16 ( p + 62, 3 );
            u32 ( p + 64, 1 );
            u32 ( p + 68, 1 );
            text ( p + 72, 128, QByteArray::number ( created.toMSecsSinceEpoch (), 16 ).rightJustified ( 16, '0' ).toUpper () + label );
            charset ( p + 200 );
            charset ( p + 264 );
            date ( p + 376, created );
            implementation ( p + 388 );
            tag ( p, 1, seq, 512 );

            p += sector;
            u32 ( p + 16, 2 );
            std::memcpy ( p + 21, "*UDF LV Info", 12 );
            u16 ( p + 44, revision );
            charset ( p + 52 );
            text ( p + 116, 128, label );
            implementation ( p + 352 );
            tag ( p, 4, seq + 1, 512 );

            p += sector;
            u32 ( p + 16, 3 );
            charset ( p + 20 );
            text ( p + 84, 128, label );
            u32 ( p + 212, sector );
            domain ( p + 216 );
            u32 ( p + 248, 2 * sector );
            u32 ( p + 264, 6 );
            u32 ( p + 268, 1 );
            implementation ( p + 272 );
            u32 ( p + 432, 16 * sector );
            u32 ( p + 436, 64 );
            p[440] = 1; // Type 1 physical partition map.
            p[441] = 6;
            u16 ( p + 442, 1 );
            tag ( p, 6, seq + 2, 446 );

            p += sector;
            u32 ( p + 16, 4 );
            u16 ( p + 20, 1 );
            std::memcpy ( p + 25, "+NSR02", 6 );
            u32 ( p + 184, 1 );
            u32 ( p + 188, partition );
            u32 ( p + 192, length );
            implementation ( p + 196 );
            tag ( p, 5, seq + 3, 512 );

            p += sector;
            u32 ( p + 16, 5 );
            tag ( p, 7, seq + 4, 24 );
            tag ( p + sector, 8, seq + 5, 512 );
        }
        // Closed logical volume with no free space.
        auto* p = base + 64 * sector;
        date ( p + 16, created );
        u32 ( p + 28, 1 );
        u64 ( p + 40, quint64 ( nodes.size () ) + 15 );
        u32 ( p + 72, 1 );
        u32 ( p + 76, 46 );
        u32 ( p + 84, length );
        implementation ( p + 88 );
        u32 ( p + 120, quint32 ( nodes.size () ) - directories );
        u32 ( p + 124, directories );
        for ( int i : { 128, 130, 132 } )
            u16 ( p + i, revision );
        tag ( p, 9, 64, 134 );
        tag ( p + sector, 8, 65, 512 );
        checkedWrite ( file, headers );
        anchor ( file, 256 );

        QByteArray set ( 2 * sector, 0 );
        p = set.data ();
        date ( p + 16, created );
        u16 ( p + 28, 3 );
        u16 ( p + 30, 3 );
        u32 ( p + 32, 1 );
        u32 ( p + 36, 1 );
        charset ( p + 48 );
        text ( p + 112, 128, label );
        charset ( p + 240 );
        text ( p + 304, 32, label );
        u32 ( p + 400, sector );
        u32 ( p + 404, nodes.at ( 0 ).block );
        domain ( p + 416 );
        tag ( p, 256, 0, 512 );
        tag ( p + sector, 8, 1, 512 );
        checkedWrite ( file, set );
    }

    void fileEntry ( int index ) const
    {
        const auto& e = nodes.at ( index );
        QByteArray data ( sector, 0 );
        auto* p = data.data ();
        u16 ( p + 20, 4 ); // ICB strategy type.
        u16 ( p + 24, 1 );
        p[27] = e.folder ? 4 : 5;
        u32 ( p + 36, UINT32_MAX );
        u32 ( p + 40, UINT32_MAX );
        u32 ( p + 44, e.folder ? 0x14a5 : 0x1084 ); // Read and traverse on read-only media.
        u16 ( p + 48, e.links );
        u64 ( p + 56, e.size );
        u64 ( p + 64, blocks ( e.size ) );
        date ( p + 72, e.modified );
        date ( p + 84, e.modified );
        date ( p + 96, e.modified );
        u32 ( p + 108, 1 );
        implementation ( p + 128 );
        u64 ( p + 160, uid ( index ) );
        quint32 here = e.block;
        quint32 start = e.start;
        quint64 left = e.size;
        for ( ;; )
        {
            const bool first = here == e.block;
            const int begin = first ? 176 : 24;
            int pos = begin;
            while ( left )
            {
                if ( pos == int ( sector ) - 8 && left > maxExtent )
                {
                    // Chain the final slot to another allocation extent. OSTA
                    // 1.02 requires a zero Previous Allocation Extent Location.
                    u32 ( p + pos, 0xc0000000u | sector );
                    u32 ( p + pos + 4, here + 1 );
                    pos += 8;
                    break;
                }
                const auto n = quint32 ( std::min<quint64> ( left, maxExtent ) );
                u32 ( p + pos, n );
                u32 ( p + pos + 4, start );
                start += quint32 ( blocks ( n ) );
                pos += 8;
                left -= n;
            }
            u32 ( p + begin - 4, quint32 ( pos - begin ) );
            tag ( p, first ? 261 : 258, here, pos );
            checkedWrite ( file, data );
            if ( !left )
                break;
            ++here;
            data.fill ( 0 );
            p = data.data ();
        }
    }

    void directory ( const Entry& e ) const
    {
        QByteArray data;
        quint64 offset = 0;
        const auto append = [ & ] ( int index, bool parent )
        {
            const auto& target = nodes.at ( index );
            const auto n = parent ? 0 : target.id.size ();
            const auto len = fidSize ( n );
            const auto pos = data.size ();
            data.append ( len, char ( 0 ) );
            auto* p = data.data () + pos;
            u16 ( p + 16, 1 );
            p[18] = parent ? 10 : target.folder ? 2 : 0;
            p[19] = char ( n );
            u32 ( p + 20, sector );
            u32 ( p + 24, target.block );
            u32 ( p + 32, uid ( index ) );
            if ( n )
                std::memcpy ( p + 38, target.id.constData (), size_t ( n ) );
            tag ( p, 257, e.start + quint32 ( offset / sector ), len );
            offset += len;
            if ( data.size () >= 128 * 1024 )
            {
                check ();
                checkedWrite ( file, data );
                data.resize ( 0 );
            }
        };
        append ( e.parent, true );
        for ( int child : e.children )
            append ( child, false );
        data.append ( qsizetype ( blocks ( offset ) * sector - offset ), char ( 0 ) );
        checkedWrite ( file, data );
    }
};

} // namespace

bool needsUdf ( const QList<IsoEntry>& items )
{
    // Some ISO readers extract each level 3 extent to the same name,
    // replacing the preceding data. A UDF file has a single 64-bit length.
    for ( const auto& e : items )
        if ( e.size > UINT32_MAX || e.path.size () > 240 || e.path.size () - e.path.lastIndexOf ( '/' ) > 65
             || ( e.folder && e.path.count ( '/' ) >= 7 )
             || e.modified.date ().year () < 1900 || e.modified.date ().year () > 2155 )
            return true;
    return false;
}

qint64 writeUdfHeader ( QFile& file, const QList<IsoEntry>& items, const Engine& engine )
{
    Volume volume{ file, engine, {} };
    const auto start = partition + volume.layout ( items );
    const auto size = qint64 ( partition + volume.length + footerBlocks ) * sector;
    checkSpace ( QFileInfo ( file ).absolutePath (), size, false );
#ifdef Q_OS_WIN
    if ( engine.preallocate )
        reserveOutput ( file, size );
#endif
    volume.descriptors ();
    for ( int i = 0; i < volume.nodes.size (); ++i )
    {
        volume.check ();
        volume.fileEntry ( i );
    }
    for ( const auto& node : std::as_const ( volume.nodes ) )
        if ( node.folder )
        {
            volume.check ();
            volume.directory ( node );
        }
    if ( file.pos () != qint64 ( start ) * sector )
        throw Error{ "UDF 目录长度和文件位置不一致。" };
    return size;
}

void writeUdfFooter ( QFile& file, qint64 size )
{
    if ( size - file.pos () != footerBlocks * sector )
        throw Error{ "UDF 数据长度和文件位置不一致。" };
    const auto last = quint32 ( size / sector ) - 1;
    anchor ( file, last - 256 );
    checkedWrite ( file, QByteArray ( 255 * sector, 0 ) );
    anchor ( file, last );
}
} // namespace az::detail
