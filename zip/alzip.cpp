// Read-only ALZ and EGG containers. Layout references (CC0):
// https://github.com/alkegi/docs/blob/master/alz.md
// https://github.com/alkegi/docs/blob/master/egg.md
#include "alzbzip.h"
#include "archive.h"
#include "eggazo.h"

#include <algorithm>
#include <libdeflate.h>
#include <limits>
#include <QBitArray>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QtEndian>
#include <QTimeZone>
#include <zlib.h>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <iconv.h>
#endif

namespace az
{
struct AlzipIndex
{
    enum Method
    {
        Store,
        Deflate,
        Bzip2,
        Azo,
        Lzma,
        AlzBzip2
    };
    struct Block
    {
        Method  method;
        quint32 crc;
        qint64  size, packed, offset;
    };
    // Physical entries are followed by synthetic directories in Archive::entries.
    QList<int>   first;
    QList<Block> blocks;
};

namespace detail
{
namespace
{
using Index           = AlzipIndex;
constexpr quint32 alz = 0x015a4c41, egg = 0x41474745, solidHeader = 0x24e5a060;
constexpr quint32 fileHeader = 0x0a8590e3, blockHeader = 0x02b50c13, end = 0x08e28222;
constexpr quint32 filename = 0x0a8591ac, comment = 0x04c63672, windows = 0x2c86950b, posix = 0x1ee922e5,
                  dummy    = 0x07463307;
constexpr qint64  MiB      = 1024 * 1024;
constexpr int     maxCount = 1'000'000;

[[noreturn]] void invalid ()
{
    throw Error{ "ALZ / EGG 文件头、数据长度或结束标记无效。" };
}
[[noreturn]] void encrypted ()
{
    throw Error{ "暂不支持加密的 ALZ / EGG 压缩包。" };
}
[[noreturn]] void split ()
{
    throw Error{ "暂不支持分卷 ALZ / EGG 压缩包。" };
}
void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

QByteArrayView mapped ( QFile& source, qint64 size )
{
    if ( size < 4 || size > std::numeric_limits<qsizetype>::max () || source.size () != size )
        invalid ();
    auto* p = source.map ( 0, size );
    if ( !p )
        throw Error{ "无法读取压缩文件。", source.errorString () };
    return { reinterpret_cast<const char*> ( p ), qsizetype ( size ) };
}

// A sub-reader cannot consume any part of the next record.
struct Reader
{
    QByteArrayView data;
    QByteArrayView take ( quint64 n )
    {
        if ( n > quint64 ( data.size () ) )
            invalid ();
        auto result = data.first ( qsizetype ( n ) );
        data        = data.sliced ( qsizetype ( n ) );
        return result;
    }
    template <class T>
    T read ()
    {
        return qFromLittleEndian<T> ( take ( sizeof ( T ) ).data () );
    }
    quint8 byte ()
    {
        return read<quint8> ();
    }
    quint16 word ()
    {
        return read<quint16> ();
    }
    quint32 dword ()
    {
        return read<quint32> ();
    }
    qint64 length ( int width = 8 )
    {
        switch ( width )
        {
        case 1:
            return byte ();
        case 2:
            return word ();
        case 4:
            return dword ();
        case 8:
        {
            const auto n = read<qint64> ();
            if ( n >= 0 )
                return n;
        }
        }
        invalid ();
    }
};

QString decode ( QByteArrayView bytes, int cp )
{
    if ( bytes.isEmpty () )
        return {};
    if ( cp == 0 )
        cp = bytes.isValidUtf8 () ? 65001 : 949;
    if ( cp == 65001 )
    {
        if ( bytes.isValidUtf8 () )
            return QString::fromUtf8 ( bytes );
        throw Error{ "无效的 UTF-8 文件名或注释。" };
    }
    if ( cp != 932 && cp != 936 && cp != 949 && cp != 950 && cp != 874 && !( cp >= 1250 && cp <= 1258 ) )
        throw Error{ "不支持此文件名编码。", QString::number ( cp ) };
#ifdef Q_OS_WIN
    QString text ( bytes.size (), Qt::Uninitialized );
    int     n = MultiByteToWideChar (
        cp,
        MB_ERR_INVALID_CHARS,
        bytes.data (),
        int ( bytes.size () ),
        reinterpret_cast<wchar_t*> ( text.data () ),
        int ( text.size () )
    );
    if ( n > 0 )
        return text.first ( n );
#else
    iconv_t conversion = iconv_open ( "UTF-8", ( "CP" + QByteArray::number ( cp ) ).constData () );
    if ( conversion != (iconv_t) -1 )
    {
        QByteArray text ( bytes.size () * 4, Qt::Uninitialized );
        char *     src = const_cast<char*> ( bytes.data () ), *dst = text.data ();
        size_t     in = bytes.size (), out = text.size ();
        auto       rc = iconv ( conversion, &src, &in, &dst, &out );
        iconv_close ( conversion );
        if ( rc == 0 && !in )
            return QString::fromUtf8 ( text.constData (), text.size () - out );
    }
#endif
    throw Error{ "无法按此编码读取文件名或注释。", QString::number ( cp ) };
}

struct Directory
{
    Archive&            a;
    const Engine&       engine;
    Reader              r;
    Index               index;
    QHash<quint32, int> ids;
    QStringList         methods;
    const QTimeZone     zone     = QTimeZone::systemTimeZone ();
    qint64              metadata = 0, packed = 0;
    int                 fields = 0;

    void limit ()
    {
        if ( a.entries.size () >= maxCount || index.blocks.size () > maxCount || metadata > 256 * MiB
             || a.size - r.data.size () - packed > 256 * MiB )
            throw Error{ "压缩包目录过大。" };
        check ( engine );
    }
    void stamp ( Entry& e, QDateTime dt )
    {
        if ( dt.isValid () )
        {
            e.modifiedMs = dt.toMSecsSinceEpoch ();
            e.modified   = dt.toString ( QStringLiteral ( "yyyy-MM-dd HH:mm:ss" ) );
        }
    }
    void block ( Entry& e, Index::Method method, quint32 crc, qint64 size, qint64 length )
    {
        if ( index.blocks.size () >= maxCount || e.folder || ( method == Index::Store && size != length ) )
            invalid ();
        const qint64 offset = a.size - r.data.size ();
        r.take ( length );
        index.blocks.append ( { method, crc, size, length, offset } );
        packed += length;
        e.packed += length;
        static const QStringList names{ "Store", "Deflate", "BZip2", "AZO", "LZMA", "ALZ BZip2" };
        const auto&              name = names.at ( method );
        if ( !methods.contains ( name ) )
            methods.append ( name );
        if ( e.method.isEmpty () )
            e.method = name;
        else if ( e.method != name )
            e.method = QStringLiteral ( "混合" );
    }
    void append ( Entry e, quint8 attr )
    {
        e.path.replace ( '\\', '/' );
        if ( e.folder && e.path.endsWith ( '/' ) )
            e.path.chop ( 1 );
        if ( e.path.isEmpty () || e.path.endsWith ( '/' ) || ( e.folder && e.size ) )
            invalid ();
        metadata += ( e.path.size () + e.comment.size () ) * 2;
        limit ();
        e.attributes = e.folder ? "D" : "A";
        if ( attr & 1 )
            e.attributes += 'R';
        if ( attr & 2 )
            e.attributes += 'H';
        if ( attr & 4 )
            e.attributes += 'S';
        if ( !e.folder && index.blocks.size () == index.first.constLast () + 1 )
            e.crc = QString::asprintf ( "%08X", unsigned ( index.blocks.constLast ().crc ) );
        a.entries.append ( std::move ( e ) );
    }
    void readAlz ()
    {
        r.take ( 4 ); // Version and archive ID.
        if ( r.data.size () < 16 )
            invalid ();
        Reader tail{ r.data.last ( 16 ) };
        if ( qFromLittleEndian<quint32> ( r.data.last ( 4 ).data () ) == 0x035a4c43 )
            split ();
        if ( tail.dword () != 0x015a4c43 )
            invalid ();
        const auto commentBytes = tail.dword ();
        tail.take ( 4 );
        if ( tail.dword () != 0x025a4c43 )
            invalid ();
        while ( r.data.size () > 16 )
        {
            const auto tag = r.dword ();
            if ( tag == 0x015a4c45 )
            {
                if ( commentBytes < 4 || commentBytes > 16 * MiB || r.data.size () != commentBytes - 4 + 16 )
                    invalid ();
                Reader notes{ r.take ( commentBytes - 4 ) };
                while ( !notes.data.isEmpty () )
                {
                    check ( engine );
                    const auto id   = notes.dword ();
                    auto       note = decode ( notes.take ( notes.word () ), a.codepage );
                    if ( id == 0xffffffff )
                        a.comment = note;
                    else if ( id < a.entries.size () )
                        a.entries[ id ].comment = note;
                    else
                        invalid ();
                }
                break;
            }
            if ( tag == 0x035a4c43 )
                split ();
            if ( tag != 0x015a4c42 )
                invalid ();
            index.first.append ( int ( index.blocks.size () ) );
            Entry      e;
            const auto nameLen = r.word ();
            const auto attr    = r.byte ();
            e.folder           = attr & 0x10;
            const auto tm = r.word (), date = r.word ();
            if ( date )
                stamp (
                    e,
                    QDateTime (
                        QDate ( 1980 + ( date >> 9 ), ( date >> 5 ) & 15, date & 31 ),
                        QTime ( tm >> 11, ( tm >> 5 ) & 63, ( tm & 31 ) * 2 ),
                        zone
                    )
                );
            const auto descriptor = r.byte ();
            if ( descriptor & 1 )
                encrypted ();
            if ( descriptor & 6 )
                invalid ();
            r.take ( 1 );
            const int width = descriptor >> 4;
            e.size = e.packed = 0;
            quint8  method    = 0;
            quint32 crc       = 0;
            qint64  length    = 0;
            if ( width )
            {
                method = r.byte ();
                if ( method > 2 )
                    invalid ();
                r.take ( 1 );
                crc    = r.dword ();
                length = r.length ( width );
                e.size = r.length ( width );
            }
            e.path = decode ( r.take ( nameLen ), a.codepage );
            if ( width )
                block (
                    e,
                    method == 2   ? Index::Deflate
                    : method == 1 ? Index::AlzBzip2
                                  : Index::Store,
                    crc,
                    e.size,
                    length
                );
            append ( std::move ( e ), attr );
        }
        if ( r.data.size () != 16 )
            invalid ();
    }
    void extra ( quint32 tag, Entry* entry = nullptr, quint8* attr = nullptr )
    {
        if ( tag == 0x24f5a262 )
            split ();
        if ( tag == solidHeader )
            invalid ();
        if ( tag == 0x08d144a8 || tag == 0x08d1470f )
            encrypted ();
        if ( tag == blockHeader || tag == fileHeader || tag == egg )
            invalid ();
        if ( ++fields > 8 * maxCount )
            invalid ();
        if ( !( fields % 256 ) )
            limit ();
        const auto flags  = r.byte ();
        const auto length = flags & 1 ? r.dword () : r.word ();
        Reader     field{ r.take ( length ) };
        if ( tag == filename || tag == comment )
        {
            if ( flags & 4 )
                encrypted ();
            if ( length > ( tag == filename ? 131072 : MiB ) )
                invalid ();
            int cp = 65001;
            if ( flags & 8 )
            {
                cp = field.word ();
                if ( !cp )
                    cp = 949;
            }
            if ( a.codepage )
                cp = a.codepage;
            if ( tag == comment )
            {
                ( entry ? entry->comment : a.comment ) = decode ( field.data, cp );
                return;
            }
            if ( !entry || !entry->path.isEmpty () )
                invalid ();
            QString parent;
            if ( flags & 16 )
            {
                const int id = ids.value ( field.dword (), -1 );
                if ( id < 0 || !a.entries.at ( id ).folder )
                    invalid ();
                parent = a.entries.at ( id ).path + '/';
            }
            auto name = decode ( field.data, cp );
            if ( name.isEmpty () || name.startsWith ( '/' ) || name.startsWith ( '\\' ) )
                invalid ();
            entry->path = parent + name;
            if ( entry->path.size () >= 32760 )
                invalid ();
        }
        else if ( tag == windows )
        {
            if ( !entry )
                invalid ();
            auto ft = field.read<quint64> ();
            if ( ft )
                stamp ( *entry, QDateTime::fromMSecsSinceEpoch ( qint64 ( ft / 10000 ) - 11644473600000LL, zone ) );
            *attr = field.byte ();
            entry->link |= *attr & 8;
            entry->folder |= *attr & 0x80;
        }
        else if ( tag == posix )
        {
            if ( !entry )
                invalid ();
            const auto mode = field.dword () & 0170000;
            entry->link |= mode && mode != 0100000 && mode != 0040000;
            entry->folder |= mode == 0040000;
            field.take ( 8 );
            const auto time = field.read<qint64> ();
            if ( time >= -11644473600LL && time <= 253402300799LL )
                stamp ( *entry, QDateTime::fromSecsSinceEpoch ( time, zone ) );
        }
        // Other length-prefixed fields are optional metadata and can be skipped.
    }
    void eggBlock ( Entry& e, qint64& remaining )
    {
        check ( engine );
        const auto method = r.byte ();
        r.take ( 1 ); // Compression hint.
        const auto size = r.dword (), length = r.dword (), crc = r.dword ();
        if ( method > 4 || size > remaining || r.dword () != end )
            invalid ();
        if ( a.solid && method != Index::Deflate )
            throw Error{ "固实 EGG 目前只支持全部数据块使用 Deflate 的压缩包。" };
        if ( a.solid && !length )
            invalid ();
        block ( e, Index::Method ( method ), crc, size, length );
        remaining -= size;
    }

    void readEgg ()
    {
        r.take ( 10 );
        quint32 tag = r.dword ();
        while ( tag != end )
        {
            if ( tag == solidHeader )
            {
                // EGG 6.2: one empty Solid Info field in the prefix.
                if ( a.solid || r.byte () || r.word () )
                    invalid ();
                a.solid = true;
            }
            else
                extra ( tag );
            tag = r.dword ();
        }
        // In solid EGG the file table precedes all data. A block can span
        // multiple members, so it has no single owner in the directory.
        Entry shared;
        shared.packed    = 0;
        qint64 remaining = 0;
        tag              = r.dword ();
        while ( tag != end )
        {
            if ( tag == comment || tag == dummy )
            {
                extra ( tag );
                tag = r.dword ();
                continue;
            }
            if ( a.solid && tag == blockHeader )
            {
                if ( a.entries.isEmpty () )
                    invalid ();
                eggBlock ( shared, remaining );
                tag = r.dword ();
                continue;
            }
            if ( tag != fileHeader || ( a.solid && !index.blocks.isEmpty () ) )
                invalid ();
            const auto id = r.dword ();
            if ( ids.contains ( id ) )
                invalid ();
            index.first.append ( int ( index.blocks.size () ) );
            Entry e;
            e.size      = r.length ();
            e.packed    = 0;
            quint8 attr = 0;
            while ( ( tag = r.dword () ) != end )
                extra ( tag, &e, &attr );
            tag = r.dword ();
            if ( a.solid )
            {
                if ( e.size > std::numeric_limits<qint64>::max () - remaining )
                    invalid ();
                remaining += e.size;
                if ( e.size )
                {
                    e.method = "Deflate";
                    e.packed = -1; // A shared block has no per-file compressed length or CRC.
                }
            }
            else
            {
                qint64 left = e.size;
                while ( tag == blockHeader )
                {
                    eggBlock ( e, left );
                    tag = r.dword ();
                }
                if ( left )
                    invalid ();
            }
            ids.insert ( id, int ( a.entries.size () ) );
            append ( std::move ( e ), attr );
        }
        if ( remaining || !r.data.isEmpty () )
            invalid ();
    }
};

// External codecs only see one data stream over pipes, never paths from a member.
// Back-pressure on stdin and a bounded read loop also allow cancellation.
template <class Consume>
void pipeBlock ( const Index::Block& b, QByteArrayView data, const Engine& engine, Consume consume )
{
    const auto program = Engine::executable ();
    if ( program.isEmpty () )
        throw Error{ "此压缩方法需要 7-Zip 编解码器。" };
    QString    type;
    QByteArray prefix, suffix;
    if ( b.method == Index::Bzip2 )
    {
        type = "-tbzip2";
    }
    else if ( b.method == Index::Lzma )
    {
        // EGG has 4 reserved bytes and 5 properties, but no LZMA-alone output length.
        if ( data.size () < 9 )
            invalid ();
        if ( qFromLittleEndian<quint32> ( data.data () + 5 ) > 256 * MiB )
            throw Error{ "EGG 的 LZMA 字典超过 256 MiB。" };
        type   = "-tlzma";
        prefix = data.sliced ( 4, 5 ).toByteArray ();
        prefix.resize ( 13 );
        qToLittleEndian<quint64> ( b.size, prefix.data () + 5 );
        data = data.sliced ( 9 );
    }
    else
    {
        // Large raw Deflate blocks use gzip framing to avoid a full-size RAM buffer.
        type   = "-tgzip";
        prefix = QByteArray::fromHex ( "1f8b08000000000000ff" );
        suffix.resize ( 8 );
        qToLittleEndian<quint32> ( b.crc, suffix.data () );
        qToLittleEndian<quint32> ( quint32 ( b.size ), suffix.data () + 4 );
    }
    QProcess process;
    process.setStandardErrorFile ( QProcess::nullDevice () );
    process.start ( program, { "x", type, "-si", "-so", "-y", "-bso0", "-bse2", "-bsp0", "-mmt=1" } );
    if ( !process.waitForStarted ( 5000 ) )
        throw Error{ "无法启动 7-Zip 编解码器。", process.errorString () };
    try
    {
        bool closed = false;
        auto send   = [ & ] ( QByteArrayView part )
        {
            if ( process.write ( part.data (), part.size () ) != part.size () )
                throw Error{ "未能将压缩数据传给 7-Zip。" };
        };
        if ( !prefix.isEmpty () )
            send ( prefix );
        while ( process.state () != QProcess::NotRunning || process.bytesAvailable () )
        {
            check ( engine );
            if ( !closed && process.bytesToWrite () < 128 * 1024 )
            {
                if ( data.isEmpty () )
                {
                    if ( !suffix.isEmpty () )
                        send ( suffix );
                    process.closeWriteChannel ();
                    closed = true;
                }
                else
                {
                    qsizetype n = std::min<qsizetype> ( data.size (), 128 * 1024 );
                    send ( data.first ( n ) );
                    data = data.sliced ( n );
                }
            }
            if ( process.bytesAvailable () )
                consume ( process.read ( 128 * 1024 ) );
            else if ( process.bytesToWrite () )
                process.waitForBytesWritten ( 25 );
            else
                process.waitForReadyRead ( 25 );
        }
        if ( !closed || process.exitStatus () != QProcess::NormalExit || process.exitCode () )
            throw Error{ "7-Zip 解码失败，数据可能已损坏。" };
    }
    catch ( ... )
    {
        if ( process.state () != QProcess::NotRunning )
        {
            process.kill ();
            process.waitForFinished ();
        }
        throw;
    }
}

struct Decoder
{
    QByteArrayView                                                                       data;
    const Engine&                                                                        engine;
    qint64                                                                               total, done = 0;
    int                                                                                  last = -1;
    std::unique_ptr<libdeflate_decompressor, decltype ( &libdeflate_free_decompressor )> codec{
        nullptr,
        libdeflate_free_decompressor
    };

    void report ( qint64 n, const QString& path )
    {
        done += n;
        const int percent = total ? int ( 100. * double ( done ) / double ( total ) ) : 100;
        if ( engine.progress && percent != last )
            engine.progress ( last = percent, path );
    }

    void unpack ( const Index::Block& b, const QString& path, QIODevice* output )
    {
        check ( engine );
        auto    input   = data.sliced ( b.offset, b.packed );
        qint64  left    = b.size;
        quint32 crc     = 0;
        auto    consume = [ & ] ( QByteArrayView bytes )
        {
            check ( engine );
            if ( bytes.size () > left )
                invalid ();
            if ( output && output->write ( bytes.data (), bytes.size () ) != bytes.size () )
                throw Error{ "无法写入解压数据。", path };
            crc = libdeflate_crc32 ( crc, bytes.data (), size_t ( bytes.size () ) );
            left -= bytes.size ();
            report ( bytes.size (), path );
        };
        if ( b.method == Index::Store )
        {
            while ( !input.isEmpty () )
            {
                qsizetype n = std::min<qsizetype> ( input.size (), MiB );
                consume ( input.first ( n ) );
                input = input.sliced ( n );
            }
        }
        else if ( b.method == Index::AlzBzip2 )
        {
            alzbzip::decode ( input, b.size, engine, consume );
        }
        else if ( b.method == Index::Azo )
        {
            eggazo::decode ( input, b.size, engine, consume );
        }
        else if ( b.method == Index::Deflate && b.size <= std::min ( 128, engine.memoryMiB ) * MiB )
        {
            if ( !codec )
                codec.reset ( libdeflate_alloc_decompressor () );
            if ( !codec )
                throw Error{ "无法分配解码器。" };
            QByteArray raw ( b.size, Qt::Uninitialized );
            size_t     used = 0;
            const auto rc   = libdeflate_deflate_decompress_ex (
                codec.get (),
                input.data (),
                size_t ( b.packed ),
                raw.data (),
                size_t ( b.size ),
                &used,
                nullptr
            );
            if ( rc != LIBDEFLATE_SUCCESS || used != size_t ( b.packed ) )
                throw Error{ "压缩数据损坏。", path };
            consume ( raw );
        }
        else
        {
            pipeBlock ( b, input, engine, consume );
        }
        if ( left || crc != b.crc )
            throw Error{ "块长度或 CRC 校验失败。", path };
    }
};

// Decode each record once in archive order. A member may begin in the
// preceding block and a block may end in the following member. Only a
// complete Deflate stream (Z_STREAM_END) resets the history for the next
// record. A block CRC is checked before the staged output can be committed.
class SolidReader
{
    Q_DISABLE_COPY_MOVE ( SolidReader )
    Decoder&                   decoder;
    const QList<Index::Block>& blocks;
    const Index::Block*        active = nullptr;
    qsizetype                  next   = 0;
    qint64                     left   = 0;
    quint32                    crc    = 0;
    bool                       ended  = true;
    z_stream                   stream{};
    QByteArray                 output{ 128 * 1024, Qt::Uninitialized };
    QByteArrayView             input, pending;

    bool fill ()
    {
        for ( ;; )
        {
            check ( decoder.engine );
            if ( !active )
            {
                if ( next == blocks.size () )
                {
                    if ( !ended )
                        throw Error{ "固实 EGG 的 Deflate 数据流未正常结束。" };
                    return false;
                }
                if ( next && ended && inflateReset ( &stream ) != Z_OK )
                    invalid ();
                active = &blocks.at ( next++ );
                input  = decoder.data.sliced ( active->offset, active->packed );
                left   = active->size;
                crc    = 0;
            }
            if ( !stream.avail_in && !input.isEmpty () )
            {
                const auto chunk = std::min ( input.size (), output.size () );
                stream.next_in   = const_cast<Bytef*> ( reinterpret_cast<const Bytef*> ( input.data () ) );
                stream.avail_in  = uInt ( chunk );
                input            = input.sliced ( chunk );
            }
            stream.next_out    = reinterpret_cast<Bytef*> ( output.data () );
            stream.avail_out   = uInt ( output.size () );
            const auto before  = stream.avail_in;
            const auto rc      = inflate ( &stream, Z_NO_FLUSH );
            const auto n       = output.size () - stream.avail_out;
            const bool drained = !stream.avail_in && input.isEmpty ();
            ended              = rc == Z_STREAM_END;
            // When a record exactly filled the buffer, the last drain can
            // legitimately return Z_BUF_ERROR without producing more bytes.
            if ( n > left || ( ended && !drained ) || ( !drained && !n && stream.avail_in == before )
                 || ( rc != Z_OK && !ended && !( rc == Z_BUF_ERROR && drained && !n ) ) )
                invalid ();
            if ( n )
            {
                pending = QByteArrayView ( output.constData (), n );
                crc     = libdeflate_crc32 ( crc, pending.data (), size_t ( n ) );
                left -= n;
            }
            if ( ended || ( drained && stream.avail_out ) )
            {
                if ( left || crc != active->crc )
                    throw Error{ "固实 EGG 块长度或 CRC 校验失败。" };
                active = nullptr;
            }
            if ( n )
                return true;
        }
    }

public:
    SolidReader ( Decoder& decoder, const QList<Index::Block>& blocks )
        : decoder ( decoder )
        , blocks ( blocks )
    {
        if ( inflateInit2 ( &stream, -MAX_WBITS ) != Z_OK )
            throw Error{ "无法初始化 Deflate 解码器。" };
    }

    ~SolidReader ()
    {
        inflateEnd ( &stream );
    }

    void readMember ( const Entry& entry, QIODevice* sink )
    {
        qint64 remaining = entry.size;
        while ( remaining )
        {
            check ( decoder.engine );
            if ( pending.isEmpty () && !fill () )
                invalid ();
            const auto n = std::min<qint64> ( remaining, pending.size () );
            if ( sink && sink->write ( pending.data (), n ) != n )
                throw Error{ "无法写入解压数据。", entry.path };
            pending = pending.sliced ( qsizetype ( n ) );
            remaining -= n;
            decoder.report ( n, entry.path );
        }
    }

    void finish ()
    {
        if ( !pending.isEmpty () || fill () )
            invalid ();
    }
};
} // namespace

// ZIP repair checks the same two block types before admitting a local record.
// No stream bytes are ever materialized under a name supplied by the archive.
void verifyZipPayload (
    QByteArrayView payload,
    bool           deflated,
    qint64         size,
    quint32        crc,
    const QString& name,
    const Engine&  engine
)
{
    Decoder reader{ payload, engine, size };
    reader.unpack ( { deflated ? Index::Deflate : Index::Store, crc, size, payload.size (), 0 }, name, nullptr );
}

bool readAlzip ( Archive& a, const Engine& engine )
{
    QFile source ( a.path );
    if ( !source.open ( QIODevice::ReadOnly ) )
        return false;
    const auto header = source.peek ( 4 );
    if ( header.size () != 4 )
        return false;
    const auto sig = qFromLittleEndian<quint32> ( header.constData () );
    if ( sig != alz && sig != egg )
        return false;
    Directory parser{ a, engine, Reader{ mapped ( source, a.size ).sliced ( 4 ) } };
    if ( sig == alz )
        parser.readAlz ();
    else
        parser.readEgg ();
    parser.index.first.append ( int ( parser.index.blocks.size () ) );
    a.format = sig == alz ? "alz" : "egg";
    a.method = parser.methods.join ( ", " );
    a.alzip  = std::make_shared<Index> ( std::move ( parser.index ) );
    return true;
}

// The same verified stream feeds test (null output), preview and private staging.
QByteArray processAlzip (
    const Archive&    a,
    const Engine&     engine,
    const QList<int>& selection,
    const QString&    stage,
    bool              preview
)
{
    QFile source ( a.path );
    if ( !source.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法打开压缩包。", a.path };
    const auto& index = *a.alzip;
    qint64      total = 0;
    if ( selection.isEmpty () )
        total = a.unpacked;
    else
        for ( auto i : selection )
            if ( !a.entries.at ( i ).folder )
                total += a.entries.at ( i ).size;
    Decoder decoder{ mapped ( source, a.size ), engine, a.solid ? a.unpacked : total };
    QBuffer buffer;
    if ( preview
         && ( selection.size () != 1 || total > Engine::previewLimit || !buffer.open ( QIODevice::WriteOnly ) ) )
        throw Error{ "无法预览指定文件。" };
    // Solid records are shared. Verify the full stream, but open files
    // and write bytes only for members in the requested selection.
    std::unique_ptr<SolidReader> solid;
    QBitArray                    chosen;
    if ( a.solid )
    {
        solid = std::make_unique<SolidReader> ( decoder, index.blocks );
        if ( !selection.isEmpty () )
        {
            chosen.resize ( a.entries.size () );
            for ( int i : selection )
                chosen.setBit ( i );
        }
    }
    const bool walkAll = a.solid || selection.isEmpty ();
    const auto count   = walkAll ? a.entries.size () : selection.size ();
    for ( int n = 0; n < count; ++n )
    {
        check ( engine );
        const int   i      = walkAll ? n : selection.at ( n );
        const auto& e      = a.entries.at ( i );
        const bool  wanted = chosen.isEmpty () || chosen.testBit ( i );
        QFile       file;
        QIODevice*  sink = preview && wanted ? &buffer : nullptr;
        if ( wanted && !stage.isEmpty () )
        {
            const QString dst = QDir ( stage ).filePath ( e.path );
            if ( !QDir ().mkpath ( e.folder ? dst : QFileInfo ( dst ).absolutePath () ) )
                throw Error{ "无法创建暂存文件夹。", e.path };
            if ( !e.folder )
            {
                file.setFileName ( dst );
                if ( !file.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) )
                    throw Error{ "无法创建暂存文件。", e.path };
                sink = &file;
            }
        }
        if ( e.folder )
            continue;
        if ( solid )
            solid->readMember ( e, sink );
        else
            for ( int k = index.first.at ( i ); k < index.first.at ( i + 1 ); ++k )
                decoder.unpack ( index.blocks.at ( k ), e.path, sink );
        if ( file.isOpen () )
        {
            if ( !file.flush () || file.size () != e.size )
                throw Error{ "无法写入暂存文件。", e.path };
            if ( e.modifiedMs )
                file.setFileTime (
                    QDateTime::fromMSecsSinceEpoch ( e.modifiedMs, QTimeZone::utc () ),
                    QFileDevice::FileModificationTime
                );
            file.close ();
            if ( file.error () != QFileDevice::NoError )
                throw Error{ "保存文件失败。", e.path };
        }
    }
    if ( solid )
        solid->finish ();
    check ( engine );
    return buffer.data ();
}
} // namespace detail
} // namespace az
