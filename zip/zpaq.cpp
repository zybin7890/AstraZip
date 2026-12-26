// ZPAQ level 2. libzpaq only sees bounded buffers and streams. All names,
// fragment destinations, selections and publication are managed by AstraZip.
#include "archive.h"
#include "third_party/libzpaq/libzpaq.h"

#include <algorithm>
#include <cstring>
#include <QBitArray>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QMap>
#include <QScopedValueRollback>
#include <QSet>
#include <QtEndian>
#include <QTimeZone>

namespace
{
constexpr qint64 MiB      = 1024 * 1024;
constexpr int    maxFiles = 200000, maxParts = 1000000, maxRefs = 4000000;
constexpr qint64 blockLimit = 128 * MiB, metadataLimit = 64 * MiB;
constexpr auto   jidac     = "jDC\x01";
constexpr auto   timestamp = "yyyyMMddHHmmss";
const QByteArray tag       = QByteArray::fromHex ( "376b5374a03183d38cb228b0d37a5051" );

[[noreturn]] void bad ( const QString& detail = {} )
{
    throw az::Error{ "ZPAQ 数据损坏或超出支持范围。", detail };
}
void check ( const az::Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw az::Error{ "已取消", {}, az::Error::Cancelled };
}
thread_local const az::Engine* active = nullptr;
thread_local qint64            ticks  = 0;

// A VM program can spend a long time in a single post-processing call.
// Bound the total work in proportion to the declared output, including EOF.
struct Work
{
    QScopedValueRollback<const az::Engine*> current;
    QScopedValueRollback<qint64>            budget;
    Work ( const az::Engine& engine, qint64 size )
        : current ( active, &engine )
        , budget ( ticks, 256 + size / 64 )
    {
        check ( engine );
    }
};
} // namespace

namespace libzpaq
{
void error ( const char* message )
{
    bad ( QString::fromLatin1 ( message ) );
}
void astraZpaqTick ()
{
    if ( !active || --ticks < 0 )
        bad ( "ZPAQ 解码指令数超过限制。" );
    check ( *active );
}
} // namespace libzpaq

namespace az
{
struct ZpaqIndex
{
    struct Block
    {
        qint64 start = 0, packed = 0;
        int    first = 0, count = 0, size = 0;
    };
    struct Part
    {
        int        offset = 0, size = 0, block = 0;
        QByteArray digest;
    };
    bool              journal = false;
    QList<Block>      blocks;
    QList<Part>       parts;
    QList<QList<int>> files;
};

namespace detail
{
namespace
{
using Block = ZpaqIndex::Block;
using Part  = ZpaqIndex::Part;
QByteArray sha1 ( QByteArrayView bytes )
{
    return QCryptographicHash::hash ( bytes, QCryptographicHash::Sha1 );
}

struct Input final : libzpaq::Reader
{
    QFile&        file;
    const Engine& engine;
    qint64        end;
    Input ( QFile& file, const Engine& engine, qint64 end )
        : file ( file )
        , engine ( engine )
        , end ( end )
    {
    }
    int read ( char* out, int n ) override
    {
        check ( engine );
        const auto left = end - file.pos ();
        if ( left <= 0 )
            bad ( "ZPAQ 数据提前结束。" );
        const auto size = file.read ( out, std::min<qint64> ( n, left ) );
        if ( size <= 0 )
            bad ( "读取 ZPAQ 数据失败。" );
        return int ( size );
    }
    int get () override
    {
        char c;
        read ( &c, 1 );
        return static_cast<unsigned char> ( c );
    }
};

struct Buffer final : libzpaq::Writer
{
    int        limit;
    QByteArray bytes;
    explicit Buffer ( int limit )
        : limit ( limit )
    {
    }
    void put ( int c ) override
    {
        if ( bytes.size () >= limit )
            bad ( "ZPAQ 长度不符。" );
        bytes.append ( char ( c ) );
    }
    void write ( const char* buf, int n ) override
    {
        if ( n < 0 || n > limit - bytes.size () )
            bad ( "ZPAQ 解码长度超过声明值。" );
        bytes.append ( buf, n );
    }
};

struct Segment
{
    QByteArray name, comment;
    int        size = 0;
    bool       journal () const
    {
        return comment.endsWith ( jidac );
    }
    char type () const
    {
        return name.at ( 17 );
    }
    quint32 number () const
    {
        bool       ok    = false;
        const auto value = name.sliced ( 18 ).toUInt ( &ok );
        if ( !ok )
            bad ( "ZPAQ 分段编号无效。" );
        return value;
    }
};

class Decoder
{
    Input                                  in;
    std::unique_ptr<libzpaq::Decompresser> decoder;
    double                                 model = 0;

public:
    Decoder ( QFile& file, const Engine& engine, qint64 pos, qint64 end )
        : in ( file, engine, end )
        , decoder ( std::make_unique<libzpaq::Decompresser> () )
    {
        check ( engine );
        if ( pos < 0 || end <= pos || !file.seek ( pos ) )
            bad ( "ZPAQ 块偏移无效。" );
        const auto header = file.peek ( 16 );
        if ( header != tag && !header.startsWith ( "zPQ" ) )
        {
            if ( !pos )
                throw Error{ "不是支持的 ZPAQ 文件。", "请使用未加密的单卷 ZPAQ 文件。" };
            bad ( "ZPAQ 块标记不符。" );
        }
        decoder->setInput ( &in );
        if ( !decoder->findBlock ( &model ) )
            bad ();
        checkMemory ( 0 );
    }
    void checkMemory ( qint64 size ) const
    {
        if ( model + size > std::clamp ( in.engine.memoryMiB, 1, 384 ) * MiB )
            throw Error{ "ZPAQ 解码模型或数据块超过内存限制。", "请使用更小的块重新压缩。" };
    }
    qint64 pos () const
    {
        return in.file.pos () - decoder->buffered ();
    }
    bool next ( Segment& s )
    {
        Buffer name ( 65535 ), comment ( 65535 );
        if ( !decoder->findFilename ( &name ) )
            return false;
        decoder->readComment ( &comment );
        s.name           = std::move ( name.bytes );
        s.comment        = std::move ( comment.bytes );
        const auto space = s.comment.indexOf ( ' ' );
        const auto text  = s.comment.left ( space < 0 ? s.comment.size () : space );
        bool       ok    = false;
        const auto n     = text.toLongLong ( &ok );
        if ( !ok || n < 0 || n > blockLimit )
            bad ( "仅支持声明分段长度且每块不超过 128 MiB 的 ZPAQ 文件。" );
        s.size = int ( n );
        if ( s.journal () )
        {
            const auto digit = [] ( char c )
            {
                return c >= '0' && c <= '9';
            };
            if ( s.name.size () != 28 || !s.name.startsWith ( "jDC" )
                 || !std::all_of ( s.name.cbegin () + 3, s.name.cbegin () + 17, digit )
                 || !std::all_of ( s.name.cbegin () + 18, s.name.cend (), digit ) )
                bad ( "ZPAQ 索引名称无效。" );
        }
        return true;
    }
    QByteArray finish ()
    {
        char data[ 21 ] = {};
        decoder->readSegmentEnd ( data );
        if ( !data[ 0 ] )
            bad ( "缺少 ZPAQ 分段校验值。" );
        return QByteArray ( data + 1, 20 );
    }
    QByteArray decode ( const Segment& s, QByteArray previous = {} )
    {
        const int total = int ( previous.size () ) + s.size;
        checkMemory ( total );
        Work   work ( in.engine, s.size );
        Buffer data ( total );
        data.bytes = std::move ( previous );
        data.bytes.reserve ( total );
        decoder->setOutput ( &data );
        qint64 remaining = MiB + 4LL * s.size;
        while ( decoder->decompress ( 8192 ) )
        {
            check ( in.engine );
            if ( ( remaining -= 8192 ) < 0 )
                bad ( "ZPAQ 中间数据超过限制。" );
        }
        decoder->setOutput ( nullptr );
        const auto digest = finish ();
        if ( data.bytes.size () != total || sha1 ( QByteArrayView ( data.bytes ).last ( s.size ) ) != digest )
            bad ( "ZPAQ 分段长度或 SHA-1 校验失败。" );
        return std::move ( data.bytes );
    }
    void finishBlock ()
    {
        if ( decoder->findFilename () )
            bad ( "ZPAQ 索引块包含多个分段。" );
    }
};

struct Cursor
{
    QByteArrayView bytes;
    QByteArrayView take ( qint64 n )
    {
        if ( n < 0 || n > bytes.size () )
            bad ( "ZPAQ 索引截断。" );
        const auto part = bytes.first ( n );
        bytes           = bytes.sliced ( n );
        return part;
    }
    quint32 u32 ()
    {
        return qFromLittleEndian<quint32> ( take ( 4 ).data () );
    }
    quint64 u64 ()
    {
        return qFromLittleEndian<quint64> ( take ( 8 ).data () );
    }
    QByteArrayView name ()
    {
        const auto n = bytes.indexOf ( '\0' );
        if ( n < 1 || n > 65535 )
            bad ( "ZPAQ 文件名无效。" );
        return take ( n + 1 ).first ( n );
    }
};

void setTime ( Entry& entry, const QByteArray& digits )
{
    if ( digits.size () != 14 )
        return;
    auto dt = QDateTime::fromString ( QString::fromLatin1 ( digits ), timestamp );
    if ( !dt.isValid () )
        return;
    dt.setTimeZone ( QTimeZone::UTC );
    entry.modified   = dt.toLocalTime ().toString ( "yyyy-MM-dd HH:mm:ss" );
    entry.modifiedMs = dt.toMSecsSinceEpoch ();
}

QString decodeName ( QByteArrayView bytes )
{
    if ( bytes.isValidUtf8 () )
        return QString::fromUtf8 ( bytes );
    // zpaq 7.15 for Windows encodes a UTF-16 surrogate pair as two
    // three-byte sequences. Only accept matched pairs, never substitutions.
    QString     result;
    const auto* s     = reinterpret_cast<const uchar*> ( bytes.data () );
    qsizetype   begin = 0;
    for ( qsizetype i = 0; i + 6 <= bytes.size (); ++i )
    {
        if ( s[ i ] != 0xed || ( s[ i + 1 ] & 0xf0 ) != 0xa0 || ( s[ i + 2 ] & 0xc0 ) != 0x80 || s[ i + 3 ] != 0xed
             || ( s[ i + 4 ] & 0xf0 ) != 0xb0 || ( s[ i + 5 ] & 0xc0 ) != 0x80 )
            continue;
        const auto stem = bytes.sliced ( begin, i - begin );
        if ( !stem.isValidUtf8 () )
            bad ( "ZPAQ 文件名编码无效。" );
        result += QString::fromUtf8 ( stem );
        result += QChar ( 0xd800 + ( ( s[ i + 1 ] & 15 ) << 6 ) + ( s[ i + 2 ] & 63 ) );
        result += QChar ( 0xdc00 + ( ( s[ i + 4 ] & 15 ) << 6 ) + ( s[ i + 5 ] & 63 ) );
        begin = i + 6;
        i += 5;
    }
    if ( !bytes.sliced ( begin ).isValidUtf8 () )
        bad ( "ZPAQ 文件名编码无效。" );
    return result + QString::fromUtf8 ( bytes.sliced ( begin ) );
}

Entry fileEntry ( QByteArrayView bytes )
{
    Entry e;
    e.path = decodeName ( bytes );
    e.path.replace ( '\\', '/' );
    qsizetype start = 0;
    while ( QStringView ( e.path ).sliced ( start ).startsWith ( u"./" ) )
        start += 2;
    if ( start )
        e.path.remove ( 0, start );
    e.folder = e.path.endsWith ( '/' );
    if ( e.folder )
        e.path.chop ( 1 );
    if ( !validPath ( e.path ) )
        throw Error{ "ZPAQ 包含不安全或不兼容的路径。", e.path };
    e.method = "ZPAQ";
    e.size   = 0;
    return e;
}

void checkMode ( char os, quint32 mode )
{
    if ( os == 'w' && ( mode & 0x400 ) )
        bad ( "ZPAQ 中含有重解析点。" );
    if ( os == 'u' )
    {
        const int type = mode & 0170000;
        if ( type && type != 0100000 && type != 0040000 )
            bad ( "ZPAQ 中含有链接或特殊条目。" );
    }
}

void checkAttributes ( QByteArrayView attrs )
{
    if ( attrs.isEmpty () )
        return;
    if ( attrs.front () == 'w' )
    {
        if ( attrs.size () != 5 )
            bad ( "ZPAQ Windows 属性无效。" );
        checkMode ( 'w', qFromLittleEndian<quint32> ( attrs.data () + 1 ) );
    }
    else if ( attrs.front () == 'u' )
    {
        if ( attrs.size () != 3 )
            bad ( "ZPAQ Unix 属性无效。" );
        checkMode ( 'u', qFromLittleEndian<quint16> ( attrs.data () + 1 ) );
    }
}

// Journal data are stored separately from their verified index. Resolve
// references from each committed update in order, keeping the latest view.
struct IndexReader
{
    struct Record
    {
        Entry      entry;
        QList<int> parts;
    };
    Archive&              archive;
    const Engine&         engine;
    ZpaqIndex&            index;
    QMap<QString, Record> records;
    QSet<QString>         touched;
    QString               previous;
    qint64                dataPos = 0, dataEnd = 0, metadata = 0, paths = 0, refs = 0;
    int                   updates   = 0;
    bool                  seenIndex = false;

    void addPath ( const Entry& e )
    {
        paths += 2LL * e.path.size () * ( e.path.count ( '/' ) + 1 );
        if ( paths > 2 * metadataLimit || records.size () >= maxFiles )
            bad ( "ZPAQ 目录超过限制。" );
    }
    void stream ( Decoder& in, Segment& s, qint64 start )
    {
        Block b{ start, 0, int ( index.parts.size () ) };
        do
        {
            if ( s.journal () )
                bad ( "不支持混合流式和日志式 ZPAQ。" );
            if ( !s.name.isEmpty () || previous.isEmpty () )
            {
                auto e = fileEntry ( s.name.isEmpty () ? archive.stem ().toUtf8 () : s.name );
                addPath ( e );
                if ( records.contains ( e.path ) )
                    bad ( "ZPAQ 包含重名项目。" );
                const auto fields = s.comment.split ( ' ' );
                setTime ( e, fields.value ( 1 ) );
                const auto mode = fields.value ( 2 );
                if ( mode.startsWith ( 'w' ) || mode.startsWith ( 'u' ) )
                {
                    bool       ok    = false;
                    const auto flags = mode.sliced ( 1 ).toUInt ( &ok );
                    if ( ok )
                        checkMode ( mode.front (), flags );
                }
                previous = e.path;
                records.insert ( previous, { std::move ( e ), {} } );
            }
            auto& r = records[ previous ];
            if ( ( r.entry.folder && s.size ) || s.size > blockLimit - b.size || index.parts.size () >= maxParts )
                bad ( "ZPAQ 流式分段超限。" );
            if ( !r.entry.folder )
            {
                r.entry.size += s.size;
                r.parts.append ( int ( index.parts.size () ) );
            }
            index.parts.append ( { b.size, s.size, int ( index.blocks.size () ), in.finish () } );
            b.size += s.size;
            ++b.count;
        }
        while ( in.next ( s ) );
        b.packed = in.pos () - start;
        if ( b.count == 1 )
        {
            auto& e  = records[ previous ].entry;
            e.packed = std::max<qint64> ( 0, e.packed ) + b.packed;
        }
        index.blocks.append ( b );
    }
    void hashes ( Cursor c, quint32 number )
    {
        const quint32 packed = c.u32 ();
        if ( !packed || packed > dataEnd - dataPos || c.bytes.isEmpty () || c.bytes.size () % 24
             || number != index.parts.size () + 1 || seenIndex )
            bad ( "ZPAQ 片段表与数据区不符。" );
        const auto n = int ( c.bytes.size () / 24 );
        if ( index.parts.size () + n > maxParts )
            bad ( "ZPAQ 片段过多。" );
        Block block{ dataPos, packed, int ( index.parts.size () ), n };
        for ( int i = 0; i < n; ++i )
        {
            if ( !( i % 1024 ) )
                check ( engine );
            const auto hash = c.take ( 20 );
            const auto size = c.u32 ();
            if ( size > blockLimit - block.size )
                bad ( "ZPAQ 数据块过大。" );
            index.parts.append (
                { block.size, int ( size ), int ( index.blocks.size () ), QByteArray ( hash.data (), hash.size () ) }
            );
            block.size += int ( size );
        }
        block.size += 4 * n + 8; // fragment sizes, first ID, count
        if ( block.size > blockLimit )
            bad ( "ZPAQ 数据块超过 128 MiB。" );
        index.blocks.append ( block );
        dataPos += packed;
    }
    void files ( Cursor c )
    {
        if ( dataPos != dataEnd )
            bad ( "缺少 ZPAQ 分块校验表。" );
        seenIndex = true;
        while ( !c.bytes.isEmpty () )
        {
            check ( engine );
            const auto date = c.u64 ();
            auto       e    = fileEntry ( c.name () );
            addPath ( e );
            const auto path = e.path;
            if ( touched.contains ( path ) )
                bad ( "ZPAQ 同一版本含有重名条目。" );
            touched.insert ( path );
            if ( !date )
            {
                records.remove ( path );
                continue;
            }
            setTime ( e, QByteArray::number ( date ) );
            const auto attrs = c.u32 ();
            if ( attrs > 65535 )
                bad ( "ZPAQ 属性过长。" );
            checkAttributes ( c.take ( attrs ) );
            const auto n = c.u32 ();
            if ( ( refs += n ) > maxRefs || n > c.bytes.size () / 4 || ( e.folder && n ) )
                bad ( "ZPAQ 文件片段数无效。" );
            QList<int> ids;
            ids.reserve ( n );
            for ( quint32 i = 0; i < n; ++i )
            {
                if ( !( i % 4096 ) )
                    check ( engine );
                const auto id = c.u32 ();
                if ( !id || id > index.parts.size () )
                    bad ( "ZPAQ 包含无效的片段引用。" );
                ids.append ( int ( id - 1 ) );
                e.size += index.parts.at ( id - 1 ).size;
            }
            records.insert ( path, { std::move ( e ), std::move ( ids ) } );
        }
    }
    qint64 journal ( Decoder& in, const Segment& s, qint64 length )
    {
        if ( ( metadata += s.size ) > metadataLimit )
            bad ( "ZPAQ 索引超过 64 MiB。" );
        const auto number = s.number ();
        if ( s.type () != 'c' && ( !updates || ( s.type () != 'h' && s.type () != 'i' ) ) )
            bad ( "不支持此 ZPAQ 日志结构。" );
        const auto data = in.decode ( s );
        in.finishBlock ();
        Cursor c{ data };
        if ( s.type () == 'c' )
        {
            if ( dataPos != dataEnd || ( updates && !seenIndex ) )
                bad ( "ZPAQ 上一版本不完整。" );
            const auto jump = c.u64 ();
            dataPos         = in.pos ();
            if ( jump > quint64 ( length - dataPos ) )
                bad ( "ZPAQ 更新未完成或数据区截断。" );
            dataEnd = dataPos + qint64 ( jump );
            touched.clear ();
            ++updates;
            seenIndex = false;
            return dataEnd;
        }
        if ( s.type () == 'h' )
            hashes ( c, number );
        else
            files ( c );
        return in.pos ();
    }
    void scan ( QFile& file )
    {
        const auto length = file.size ();
        qint64     pos    = 0;
        for ( int count = 0; pos < length; ++count )
        {
            if ( count >= maxParts )
                bad ( "ZPAQ 块数过多。" );
            Decoder in ( file, engine, pos, length );
            Segment s;
            if ( !in.next ( s ) )
                bad ( "ZPAQ 空数据块。" );
            if ( !pos )
                index.journal = s.journal ();
            if ( s.journal () != index.journal )
                bad ( "不支持混合流式和日志式 ZPAQ。" );
            if ( index.journal )
                pos = journal ( in, s, length );
            else
            {
                stream ( in, s, pos );
                pos = in.pos ();
            }
        }
        if ( !pos || dataPos != dataEnd || ( index.journal && !seenIndex ) )
            bad ( "ZPAQ 文件索引不完整。" );
        archive.format = "zpaq";
        archive.solid  = index.journal;
        archive.method = index.journal ? "ZPAQ" : "ZPAQ stream";
        if ( updates > 1 )
            archive.comment = QString ( "显示最近一次更新的文件（共 %1 个版本）。" ).arg ( updates );
        archive.entries.reserve ( records.size () );
        index.files.reserve ( records.size () );
        for ( auto& r : records )
        {
            archive.entries.append ( std::move ( r.entry ) );
            index.files.append ( std::move ( r.parts ) );
        }
    }
};

QByteArray decodeBlock ( QFile& file, const ZpaqIndex& index, const Block& b, const Engine& engine )
{
    Decoder decoder ( file, engine, b.start, b.start + b.packed );
    decoder.checkMemory ( b.size );
    Segment    s;
    QByteArray data;
    if ( index.journal )
    {
        if ( !decoder.next ( s ) || !s.journal () || s.type () != 'd' || s.number () != b.first + 1
             || s.size != b.size )
            bad ( "ZPAQ 数据块与索引不符。" );
        data = decoder.decode ( s );
        decoder.finishBlock ();
        Cursor tail{ QByteArrayView ( data ).last ( 4 * b.count + 8 ) };
        for ( int i = 0; i < b.count; ++i )
            if ( tail.u32 () != index.parts.at ( b.first + i ).size )
                bad ( "ZPAQ 片段长度不符。" );
        const auto first = tail.u32 ();
        if ( ( first && first != b.first + 1 ) || tail.u32 () != b.count )
            bad ( "ZPAQ 片段编号不符。" );
    }
    else
    {
        data.reserve ( b.size );
        for ( int i = 0; i < b.count; ++i )
        {
            if ( !decoder.next ( s ) || s.journal () || s.size != index.parts.at ( b.first + i ).size )
                bad ( "ZPAQ 流式分段与索引不符。" );
            data = decoder.decode ( s, std::move ( data ) );
        }
        decoder.finishBlock ();
    }
    if ( decoder.pos () != b.start + b.packed || data.size () != b.size )
        bad ( "ZPAQ 数据块边界不符。" );
    for ( int i = 0; i < b.count; ++i )
    {
        const auto& p = index.parts.at ( b.first + i );
        check ( engine );
        if ( sha1 ( QByteArrayView ( data ).sliced ( p.offset, p.size ) ) != p.digest )
            bad ( "ZPAQ 文件片段 SHA-1 校验失败。" );
    }
    return data;
}

} // namespace

bool readZpaq ( Archive& a, const Engine& engine )
{
    if ( !a.path.endsWith ( ".zpaq", Qt::CaseInsensitive ) )
        return false;
    QFile file ( a.path );
    if ( !file.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法读取 ZPAQ 文件。", file.errorString () };
    auto index = std::make_shared<ZpaqIndex> ();
    IndexReader{ a, engine, *index }.scan ( file );
    unchanged ( a );
    a.zpaq = std::move ( index );
    return true;
}

QByteArray processZpaq (
    const Archive&    a,
    const Engine&     engine,
    const QList<int>& selection,
    const QString&    stage,
    bool              preview
)
{
    const auto& index = *a.zpaq;
    const bool  test  = stage.isEmpty () && !preview;
    QFile       file ( a.path );
    if ( !file.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法读取 ZPAQ 文件。", file.errorString () };
    QByteArray result;
    if ( preview )
    {
        if ( selection.size () != 1 || a.entries.at ( selection.first () ).size > Engine::previewLimit )
            throw Error{ "ZPAQ 预览超出限制。" };
        result.resize ( a.entries.at ( selection.first () ).size );
    }
    // Reverse the fragment references once. Each selected block is decoded
    // once even if several files or versions share its fragments.
    struct Place
    {
        int    row, part;
        qint64 offset;
    };
    QHash<int, QList<Place>> requests;
    QBitArray                created ( a.entries.size () );
    QList<int>               last ( a.entries.size (), -1 );
    for ( int row : selection )
    {
        check ( engine );
        const auto& e = a.entries.at ( row );
        if ( !preview )
        {
            const auto path = stage + '/' + e.path;
            ensureDirectory ( e.folder ? path : QFileInfo ( path ).absolutePath () );
        }
        if ( e.folder )
            continue;
        qint64 size = 0;
        for ( int id : index.files.at ( row ) )
        {
            const auto& p = index.parts.at ( id );
            requests[ p.block ].append ( { row, id, size } );
            last[ row ] = std::max ( last.at ( row ), p.block );
            size += p.size;
        }
        if ( size != e.size )
            bad ( "ZPAQ 文件长度不符。" );
        if ( !preview && last.at ( row ) < 0 )
        {
            QFile output ( stage + '/' + e.path );
            if ( !output.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
                throw Error{ "无法创建空文件。", e.path };
            if ( e.modifiedMs )
                output.setFileTime ( QDateTime::fromMSecsSinceEpoch ( e.modifiedMs ), QFile::FileModificationTime );
        }
    }
    int       completed = 0;
    const int total     = test ? int ( index.blocks.size () ) : int ( requests.size () );
    for ( int i = 0; i < index.blocks.size (); ++i )
    {
        if ( !test && !requests.contains ( i ) )
            continue;
        check ( engine );
        const auto bytes = decodeBlock ( file, index, index.blocks.at ( i ), engine );
        if ( !test )
        {
            const auto& places = requests.constFind ( i ).value ();
            for ( int j = 0; j < places.size (); )
            {
                check ( engine );
                const int   row = places.at ( j ).row;
                const auto& e   = a.entries.at ( row );
                QFile       output;
                if ( !preview )
                {
                    output.setFileName ( stage + '/' + e.path );
                    if ( !output.open (
                             QIODevice::ReadWrite
                             | ( created.at ( row ) ? QIODevice::ExistingOnly : QIODevice::NewOnly )
                         ) )
                        throw Error{ "无法写入 ZPAQ 解压文件。", e.path };
                    created.setBit ( row );
                }
                while ( j < places.size () && places.at ( j ).row == row )
                {
                    check ( engine );
                    const auto& place = places.at ( j++ );
                    const auto& p     = index.parts.at ( place.part );
                    if ( !p.size )
                        continue;
                    const auto* data = bytes.constData () + p.offset;
                    if ( preview )
                        std::memcpy ( result.data () + place.offset, data, p.size );
                    else if ( !output.seek ( place.offset ) || output.write ( data, p.size ) != p.size )
                        throw Error{ "ZPAQ 文件写入不完整。", e.path };
                }
                if ( !preview && !output.flush () )
                    throw Error{ "ZPAQ 文件写入失败。", e.path };
                if ( !preview && last.at ( row ) == i && e.modifiedMs )
                    output.setFileTime ( QDateTime::fromMSecsSinceEpoch ( e.modifiedMs ), QFile::FileModificationTime );
            }
        }
        if ( engine.progress )
            engine.progress ( ++completed * 100 / total, test ? "正在校验 ZPAQ" : "正在解压 ZPAQ" );
    }
    unchanged ( a );
    return result;
}

namespace
{
template <typename T>
void appendLE ( QByteArray& dst, T value )
{
    const auto little = qToLittleEndian ( value );
    dst.append ( reinterpret_cast<const char*> ( &little ), sizeof little );
}

// Write one standard, independently verifiable journaling snapshot. Data
// blocks stay small and only fragment hashes and file metadata are retained.
class Snapshot
{
    const Engine&                 engine;
    const Pack&                   options;
    QFile                         file;
    const QByteArray              prefix = "jDC" + QDateTime::currentDateTimeUtc ().toString ( timestamp ).toLatin1 ();
    const QByteArray              method;
    const int                     chunk;
    QSet<QString>                 names;
    QList<QPair<int, QByteArray>> tables;
    QList<QByteArray>             catalogs;
    QByteArray                    data, sizes, hashes;
    int                           next = 1, first = 1;
    qint64                        metadata = 8, paths = 0;
    void                          account ( qint64 size )
    {
        if ( ( metadata += size ) > metadataLimit )
            throw Error{ "ZPAQ 目录超过 64 MiB 限制。" };
    }
    int write ( char type, int id, const QByteArray& bytes )
    {
        Work                  guard ( engine, bytes.size () );
        const auto            header = prefix + type + QByteArray::number ( id ).rightJustified ( 10, '0' );
        libzpaq::StringBuffer input;
        input.write ( bytes.constData (), int ( bytes.size () ) );
        Buffer output ( int ( 2 * bytes.size () + 65536 ) );
        libzpaq::compressBlock (
            &input,
            &output,
            type == 'd' ? method.constData () : "0",
            header.constData (),
            jidac,
            true
        );
        check ( engine );
        if ( file.write ( output.bytes ) != output.bytes.size () )
            throw Error{ "无法写入 ZPAQ 文件。", file.errorString () };
        return int ( output.bytes.size () );
    }
    void commitHeader ( quint64 length )
    {
        QByteArray header;
        appendLE ( header, length );
        write ( 'c', 1, header );
    }
    void flushData ()
    {
        if ( first == next )
            return;
        data += sizes;
        appendLE ( data, quint32 ( 0 ) );
        appendLE ( data, quint32 ( next - first ) );
        QByteArray table;
        appendLE ( table, quint32 ( write ( 'd', first, data ) ) );
        table += hashes;
        account ( table.size () );
        tables.append ( { first, std::move ( table ) } );
        first = next;
        data.clear ();
        sizes.clear ();
        hashes.clear ();
    }
    void addFile ( const QFileInfo& info, QByteArray& record )
    {
        QFile input ( info.absoluteFilePath () );
        if ( !input.open ( QIODevice::ReadOnly ) )
            throw Error{ "无法读取源文件。", info.filePath () };
        const auto   length = info.size ();
        const qint64 count  = length > 0 ? 1 + ( length - 1 ) / chunk : 1;
        if ( count > maxParts - next + 1 )
            throw Error{ "ZPAQ 文件片段过多。" };
        appendLE ( record, quint32 ( count ) );
        for ( int i = 0; i < count; ++i )
        {
            check ( engine );
            const auto n    = std::min<qint64> ( chunk, length - input.pos () );
            const auto part = input.read ( n );
            if ( part.size () != n || input.error () != QFile::NoError )
                throw Error{ "源文件读取不完整。", info.filePath () };
            if ( data.size () + sizes.size () + n + 12 > 4 * chunk || next - first >= 16384 )
                flushData ();
            data += part;
            appendLE ( sizes, quint32 ( n ) );
            hashes += sha1 ( part );
            appendLE ( hashes, quint32 ( n ) );
            appendLE ( record, quint32 ( next++ ) );
        }
        if ( input.size () != length || QFileInfo ( input ).lastModified () != info.lastModified () )
            throw Error{ "源文件在压缩时已更改。", info.filePath () };
    }
    void add ( const QDir& base, const QFileInfo& info )
    {
        check ( engine );
        if ( options.skipThumbs && info.isFile ()
             && info.fileName ().compare ( "Thumbs.db", Qt::CaseInsensitive ) == 0 )
            return;
        const auto path = base.relativeFilePath ( info.absoluteFilePath () );
        const auto key  = path.normalized ( QString::NormalizationForm_C ).toCaseFolded ();
        const auto name = path.toUtf8 ();
        if ( linked ( info ) || ( !info.isFile () && !info.isDir () ) || !validPath ( path ) || name.size () > 65534
             || names.contains ( key ) )
            throw Error{ "源项目名称不兼容或重名。", path };
        paths += 2LL * path.size () * ( path.count ( '/' ) + 1 );
        if ( names.size () >= maxFiles || paths > 2 * metadataLimit )
            throw Error{ "ZPAQ 目录超过限制。" };
        names.insert ( key );
        if ( engine.progress && ( names.size () % 256 == 1 || info.size () > chunk ) )
            engine.progress ( -1, "正在压缩 " + path );
        QByteArray record;
        const auto date = info.lastModified ().toUTC ().toString ( timestamp ).toULongLong ();
        if ( !date )
            throw Error{ "无法读取文件时间。", path };
        appendLE ( record, quint64 ( date ) );
        record += name;
        if ( info.isDir () )
            record += '/';
        record += '\0';
        appendLE ( record, quint32 ( 0 ) ); // no platform-specific attributes
        if ( info.isDir () )
            appendLE ( record, quint32 ( 0 ) );
        else
            addFile ( info, record );
        account ( record.size () );
        if ( catalogs.isEmpty () || catalogs.last ().size () + record.size () > MiB )
            catalogs.append ( QByteArray () );
        catalogs.last () += record;
    }

public:
    Snapshot ( const QString& part, const Pack& options, const Engine& engine )
        : engine ( engine )
        , options ( options )
        , file ( part )
        , method (
              options.level <= 1                         ? "1"
              : options.level == 3 || options.level >= 7 ? "3"
                                                         : "2"
          )
        , chunk ( engine.memoryMiB < 64 ? 128 * 1024 : MiB - 1024 )
    {
    }
    void pack ( const QStringList& inputs )
    {
        if ( !file.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) )
            throw Error{ "无法创建 ZPAQ 临时文件。", file.errorString () };
        commitHeader ( 0 );
        const qint64 start = file.pos ();
        for ( const auto& path : inputs )
        {
            const QFileInfo info ( path );
            const auto      base = info.absoluteDir ();
            add ( base, info );
            if ( !info.isDir () )
                continue;
            QDirIterator it (
                path,
                QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                QDirIterator::Subdirectories
            );
            while ( it.hasNext () )
                add ( base, it.nextFileInfo () );
        }
        if ( catalogs.isEmpty () )
            throw Error{ "没有可压缩的文件。" };
        flushData ();
        const auto dataLength = file.pos () - start;
        for ( const auto& table : std::as_const ( tables ) )
            write ( 'h', table.first, table.second );
        int id = 1;
        for ( const auto& catalog : std::as_const ( catalogs ) )
            write ( 'i', id++, catalog );
        // Stored c blocks are fixed length. Fill in the skip distance only
        // after all data, hashes and catalogs were written successfully.
        if ( !file.seek ( 0 ) )
            throw Error{ "无法更新 ZPAQ 索引。", file.errorString () };
        commitHeader ( dataLength );
        if ( file.pos () != start || !file.flush () )
            throw Error{ "写入 ZPAQ 索引失败。", file.errorString () };
        file.close ();
        check ( engine );
    }
};
} // namespace

void writeZpaq ( const QString& part, const QStringList& inputs, const Pack& opts, const Engine& engine )
{
    Snapshot ( part, opts, engine ).pack ( inputs );
}

} // namespace detail
} // namespace az
