// ISO 9660 and Joliet share the same file extents. Only metadata is written
// twice. Large files and extended names use the separate UDF writer.
#include "iso_writer.h"

#include <algorithm>
#include <utility>
#include <cstring>
#include <libdeflate.h>
#include <QDir>
#include <QFile>
#include <QSet>
#include <QtEndian>

namespace az::detail
{
namespace
{
constexpr quint64 sector = 2048;

quint64 sectors ( quint64 bytes )
{
    return ( bytes + sector - 1 ) / sector;
}

void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

template<typename T>
void both ( char* p, T value )
{
    qToLittleEndian ( value, p );
    qToBigEndian ( value, p + sizeof ( T ) );
}

QByteArray joliet ( QStringView text )
{
    QByteArray result ( text.size () * 2, Qt::Uninitialized );
    char* out = result.data ();
    for ( QChar c : text )
    {
        if ( c.isSurrogate () || c.unicode () == 0xfffe || c.unicode () == 0xffff )
            throw Error{ "此名称含有 Joliet 无法表示的字符，请改用 ZIP 或 7Z。", text.toString () };
        qToBigEndian ( quint16 ( c.unicode () ), out );
        out += 2;
    }
    return result;
}

// The primary tree uses unique ASCII 8.3 aliases for older readers. The
// supplementary tree preserves the exact original names, including case.
QByteArray primary (
    QString name, bool folder, QSet<QByteArray>& used, QHash<QByteArray, int>& suffixes
)
{
    const auto clean = [] ( QStringView part )
    {
        auto result = part.toString ().toLatin1 ().toUpper ();
        for ( char& c : result )
            if ( !( ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) ) )
                c = '_';
        return result;
    };
    const auto dot = folder ? -1 : name.lastIndexOf ( '.' );
    const QByteArray base = clean ( dot > 0 ? QStringView ( name ).left ( dot ) : QStringView ( name ) ).left ( 8 );
    QByteArray ext;
    if ( !folder )
    {
        ext = ".";
        if ( dot > 0 )
            ext += clean ( QStringView ( name ).mid ( dot + 1, 3 ) );
        ext += ";1";
    }
    QByteArray id = base + ext;
    if ( used.contains ( id ) )
    {
        int& counter = suffixes[ id ];
        do
        {
            const auto suffix = "_" + QByteArray::number ( ++counter );
            if ( suffix.size () > 8 )
                throw Error{ "同一目录中的 ISO 短文件名过多。", name };
            id = base.left ( 8 - suffix.size () ) + suffix + ext;
        }
        while ( used.contains ( id ) );
    }
    used.insert ( id );
    return id;
}

QByteArray timestamp ( const QDateTime& utc )
{
    const auto date = utc.date ();
    const auto time = utc.time ();
    if ( !utc.isValid () || date.year () < 1900 || date.year () > 2155 )
        throw Error{ "ISO 仅支持 1900 至 2155 年的修改日期。" };
    const char bytes[]{ char ( date.year () - 1900 ), char ( date.month () ), char ( date.day () ),
                        char ( time.hour () ), char ( time.minute () ), char ( time.second () ), 0 };
    return QByteArray ( bytes, 7 );
}

struct Node
{
    struct View
    {
        QByteArray id;
        QList<int> children;
        quint32 block = 0;
        quint32 length = 0;
        quint16 number = 0;
    };
    View view[2];
    int parent = 0;
    QByteArray time;
    quint64 size = 0;
    bool folder = true;
};

struct Tree
{
    QList<int> directories;
    quint32 tableSize = 0, little = 0, big = 0;
};

struct Image
{
    QFile& file;
    const Engine& engine;
    QList<Node> nodes;
    Tree trees[2];
    quint64 next = 19; // 16 sectors reserved, primary, Joliet, terminator.
    QDateTime created = QDateTime::currentDateTimeUtc ();

    quint32 allocate ( quint64 blocks )
    {
        const auto start = next;
        if ( blocks > UINT32_MAX - next )
            throw Error{ "映像超出 ISO 可表示的容量，请改用其他格式。" };
        next += blocks;
        return quint32 ( start );
    }

    void scan ( const QList<IsoEntry>& items )
    {
        nodes.reserve ( items.size () + 1 );
        Node root;
        root.time = timestamp ( created );
        for ( auto& view : root.view )
            view.id = QByteArray ( 1, 0 );
        nodes.append ( root );
        QHash<QString, int> parents;
        parents.insert ( {}, 0 );
        for ( const auto& item : items )
        {
            check ( engine );
            const auto slash = item.path.lastIndexOf ( '/' );
            const auto name = item.path.mid ( slash + 1 );
            if ( !item.folder && item.size > UINT32_MAX )
                throw Error{ "文件超出 ISO 容量上限。", item.path };
            if ( name.size () > 64 || item.path.size () > 240 )
                throw Error{ "Joliet 名称最多 64 个字符，路径最多 240 个字符。", item.path };
            if ( item.folder && ( item.path.count ( '/' ) >= 7 || parents.size () == UINT16_MAX ) )
                throw Error{ "ISO 最多支持 7 层子目录和 65534 个子目录。", item.path };
            Node node;
            node.parent = slash < 0 ? 0 : parents.value ( item.path.left ( slash ), -1 );
            if ( node.parent < 0 )
                throw Error{ "ISO 缺少上级目录。", item.path };
            node.folder = item.folder;
            node.size = item.size;
            node.time = timestamp ( item.modified );
            node.view[1].id = joliet ( name );
            if ( !item.folder )
                node.view[1].id += joliet ( u";1" );
            const auto index = int ( nodes.size () );
            if ( item.folder )
                parents.insert ( item.path, index );
            nodes[ node.parent ].view[1].children.append ( index );
            nodes.append ( std::move ( node ) );
        }
        for ( auto& node : nodes )
        {
            if ( !node.folder )
                continue;
            auto& children = node.view[1].children;
            std::sort ( children.begin (), children.end (), [ this ] ( int a, int b )
            {
                return nodes.at ( a ).view[1].id < nodes.at ( b ).view[1].id;
            } );
            QSet<QByteArray> used;
            QHash<QByteArray, int> suffixes;
            for ( int index : std::as_const ( children ) )
            {
                const auto& path = items.at ( index - 1 ).path;
                auto& child = nodes[ index ];
                child.view[0].id = primary ( path.section ( '/', -1 ), child.folder, used, suffixes );
            }
            auto& ascii = node.view[0].children;
            ascii = children;
            std::sort ( ascii.begin (), ascii.end (), [ this ] ( int a, int b )
            {
                return nodes.at ( a ).view[0].id < nodes.at ( b ).view[0].id;
            } );
        }
    }

    // Traverse directories in path table order. Numbering differs between
    // the two trees when non-ASCII names sort differently from their aliases.
    void paths ( int t )
    {
        auto& tree = trees[t];
        tree.directories.append ( 0 );
        for ( auto i = 0; i < tree.directories.size (); ++i )
        {
            auto& view = nodes[ tree.directories.at ( i ) ].view[t];
            view.number = quint16 ( i + 1 );
            tree.tableSize += quint32 ( 8 + view.id.size () + ( view.id.size () % 2 ) );
            for ( int child : std::as_const ( view.children ) )
                if ( nodes.at ( child ).folder )
                    tree.directories.append ( child );
        }
        tree.little = allocate ( sectors ( tree.tableSize ) );
        tree.big = allocate ( sectors ( tree.tableSize ) );
    }

    void put ( const QByteArray& bytes )
    {
        check ( engine );
        if ( file.write ( bytes ) != bytes.size () )
            throw Error{ "写入 ISO 目录失败。", file.errorString () };
    }

    static void record (
        char* p, const Node& node, int t, const QByteArray& name
    )
    {
        const auto& view = node.view[t];
        const auto length = node.folder ? view.length : quint32 ( node.size );
        p[0] = char ( 33 + name.size () + ( name.size () % 2 == 0 ) );
        both ( p + 2, view.block );
        both ( p + 10, quint32 ( length ) );
        std::memcpy ( p + 18, node.time.constData (), 7 );
        p[25] = node.folder ? 2 : 0;
        both ( p + 28, quint16 ( 1 ) );
        p[32] = char ( name.size () );
        std::memcpy ( p + 33, name.constData (), size_t ( name.size () ) );
    }

    // Size and emit using the same packing rules. No directory record can
    // cross a sector boundary.
    quint32 directory ( int index, int t, bool emitData )
    {
        QByteArray buffer ( emitData ? sector : 0, 0 );
        quint64 count = 0;
        qsizetype at = 0;
        const auto finish = [ & ]
        {
            if ( emitData )
            {
                put ( buffer );
                buffer.fill ( 0 );
            }
            at = 0;
            count += sector;
        };
        const auto append = [ & ] ( const Node& node, const QByteArray& id )
        {
            const auto length = 33 + id.size () + ( id.size () % 2 == 0 );
            if ( at + length > qsizetype ( sector ) )
                finish ();
            if ( emitData )
                record ( buffer.data () + at, node, t, id );
            at += length;
        };
        const auto& dir = nodes.at ( index );
        append ( dir, QByteArray ( 1, 0 ) );
        append ( nodes.at ( dir.parent ), QByteArray ( 1, 1 ) );
        for ( int child : dir.view[t].children )
        {
            const auto& node = nodes.at ( child );
            append ( node, node.view[t].id );
        }
        finish ();
        if ( count > UINT32_MAX )
            throw Error{ "ISO 单个目录过大。" };
        return quint32 ( count );
    }

    void descriptor ( int type )
    {
        QByteArray bytes ( sector, 0 );
        auto* p = bytes.data ();
        p[0] = char ( type );
        std::memcpy ( p + 1, "CD001", 5 );
        p[6] = 1;
        if ( type != 255 )
        {
            const int t = type - 1;
            const auto& tree = trees[t];
            const auto field = [ = ] ( int start, int length, const QString& text )
            {
                const auto value = t ? joliet ( text.leftJustified ( length / 2, ' ' ) )
                                     : text.toLatin1 ().leftJustified ( length, ' ' );
                std::memcpy ( p + start, value.constData (), size_t ( value.size () ) );
            };
            field ( 8, 32, {} );
            field ( 40, 32, "ASTRAZIP" );
            if ( t )
                std::memcpy ( p + 88, "%/E", 3 );
            both ( p + 80, quint32 ( next ) );
            both ( p + 120, quint16 ( 1 ) );
            both ( p + 124, quint16 ( 1 ) );
            both ( p + 128, quint16 ( sector ) );
            both ( p + 132, tree.tableSize );
            qToLittleEndian ( tree.little, p + 140 );
            qToBigEndian ( tree.big, p + 148 );
            record ( p + 156, nodes.first (), t, QByteArray ( 1, 0 ) );
            field ( 190, 384, {} );
            field ( 574, 128, "ASTRAZIP" );
            for ( int pos : { 702, 739, 776 } )
                field ( pos, 37, {} );
            const auto date = created.toString ( "yyyyMMddHHmmss00" ).toLatin1 ();
            for ( int pos : { 813, 830 } )
                std::memcpy ( p + pos, date.constData (), 16 );
            for ( int pos : { 847, 864 } )
                std::memset ( p + pos, '0', 16 );
            p[881] = 1;
        }
        put ( bytes );
    }

    void table ( int t, bool big )
    {
        const auto& tree = trees[t];
        QByteArray bytes ( qsizetype ( sectors ( tree.tableSize ) * sector ), 0 );
        auto* p = bytes.data ();
        for ( int index : tree.directories )
        {
            const auto& node = nodes.at ( index );
            const auto& view = node.view[t];
            const auto parent = nodes.at ( node.parent ).view[t].number;
            p[0] = char ( view.id.size () );
            if ( big )
            {
                qToBigEndian ( view.block, p + 2 );
                qToBigEndian ( parent, p + 6 );
            }
            else
            {
                qToLittleEndian ( view.block, p + 2 );
                qToLittleEndian ( parent, p + 6 );
            }
            std::memcpy ( p + 8, view.id.constData (), size_t ( view.id.size () ) );
            p += 8 + view.id.size () + ( view.id.size () % 2 );
        }
        put ( bytes );
    }

    qint64 write ( const QList<IsoEntry>& items )
    {
        scan ( items );
        paths ( 0 );
        paths ( 1 );
        for ( int t : { 0, 1 } )
            for ( int index : std::as_const ( trees[t].directories ) )
            {
                check ( engine );
                auto& view = nodes[ index ].view[t];
                view.length = directory ( index, t, false );
                view.block = allocate ( view.length / sector );
            }
        const auto start = next * sector;
        for ( auto& node : nodes )
            if ( !node.folder )
            {
                const auto block = node.size ? allocate ( sectors ( node.size ) ) : 0;
                node.view[0].block = node.view[1].block = block;
            }
        const qint64 size = qint64 ( next * sector );
        checkSpace ( QFileInfo ( file ).absolutePath (), size, false );
#ifdef Q_OS_WIN
        if ( engine.preallocate )
            reserveOutput ( file, size );
#endif
        put ( QByteArray ( 16 * sector, 0 ) );
        descriptor ( 1 );
        descriptor ( 2 );
        descriptor ( 255 );
        for ( int t : { 0, 1 } )
        {
            table ( t, false );
            table ( t, true );
        }
        for ( int t : { 0, 1 } )
            for ( int index : std::as_const ( trees[t].directories ) )
                directory ( index, t, true );
        if ( quint64 ( file.pos () ) != start )
            throw Error{ "ISO 目录长度和文件位置不一致。" };
        return size;
    }
};
} // namespace

qint64 writeIsoHeader ( QFile& file, const QList<IsoEntry>& items, const Engine& engine )
{
    Image image{ file, engine, {}, {} };
    return image.write ( items );
}

void verifyIso (
    const QString& path, const QList<IsoEntry>& items, qint64 dataOffset, qint64 dataEnd, quint32 payloadCrc, Engine& engine
)
{
    // ISO has no file checksums. Validate the names a reader sees, then
    // compare a CRC of all payload sectors with the bytes supplied on write.
    if ( engine.progress )
        engine.progress ( -1, "正在验证光盘映像" );
    const auto archive = engine.open ( path );
    if ( archive.format != ( dataEnd == archive.size ? "iso" : "udf" ) || items.size () != archive.entries.size () )
        throw Error{ "ISO 目录校验失败。" };
    for ( const auto& item : items )
    {
        check ( engine );
        const auto& entry = archive.entry ( item.path );
        if ( entry.folder != item.folder || ( !item.folder && quint64 ( entry.size ) != item.size ) )
            throw Error{ "ISO 项目校验失败。", item.path };
    }
    QFile input ( path );
    if ( !input.open ( QIODevice::ReadOnly ) || !input.seek ( dataOffset ) )
        throw Error{ "无法读取 ISO 数据。", input.errorString () };
    QByteArray buffer ( 2 << 20, Qt::Uninitialized );
    quint32 crc = 0;
    while ( input.pos () < dataEnd )
    {
        check ( engine );
        const auto n = input.read ( buffer.data (), std::min<qint64> ( buffer.size (), dataEnd - input.pos () ) );
        if ( n <= 0 )
            throw Error{ "读取 ISO 数据失败。", input.errorString () };
        crc = libdeflate_crc32 ( crc, buffer.constData (), size_t ( n ) );
    }
    if ( input.pos () != dataEnd || crc != payloadCrc || input.size () != archive.size )
        throw Error{ "ISO 数据校验失败。" };
}
} // namespace az::detail
