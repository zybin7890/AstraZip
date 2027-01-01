#include "adaptive.h"

#include "archive.h"
#include "zip_writer.h"

#include <libdeflate.h>
#include <QCryptographicHash>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QtEndian>
#include <zlib.h>

namespace az
{
namespace
{
constexpr qint64 MiB = 1024 * 1024;
// Opening a legacy AstraZip-L2-v1 wrapper materializes this one intermediate ZIP,
// never the original files. New archive creation never emits double-layer wrappers.
constexpr qint64 maxIntermediate = 256 * MiB;

QString layerFile ( const QString& path, const Engine& engine )
{
    QFile in ( path );
    if ( !in.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法读取内层 ZIP。", in.errorString () };
    QCryptographicHash hash ( QCryptographicHash::Sha256 );
    QByteArray         buffer ( MiB, Qt::Uninitialized );
    while ( !in.atEnd () )
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const auto n = in.read ( buffer.data (), buffer.size () );
        if ( n <= 0 )
            throw Error{ "读取内层 ZIP 失败。", in.errorString () };
        hash.addData ( QByteArrayView ( buffer.constData (), n ) );
    }
    return "AstraZip-L2-v1-" + QString::fromLatin1 ( hash.result ().toHex () ) + ".zip";
}

} // namespace

// Probe at most 192 KiB. This estimates short-range matches only. The 7z
// planner separately checks whether distant blocks share content.
int detail::sampleRatio ( const QString& path, qint64 bytes )
{
    QFile in ( path );
    if ( !in.open ( QIODevice::ReadOnly ) || in.size () != bytes || bytes <= 0 )
        return -1;
    const auto length = std::min<qint64> ( bytes, 64 * 1024 );
    const int  count  = bytes >= length * 3 ? 3 : 1;
    QByteArray out ( compressBound ( uLong ( length ) ), Qt::Uninitialized );
    qint64     packed = 0;
    for ( int i = 0; i < count; ++i )
    {
        if ( !in.seek ( i * ( ( bytes - length ) / 2 ) ) )
            return -1;
        const auto data = in.read ( length );
        uLongf     size = uLongf ( out.size () );
        if ( data.size () != length
             || compress2 (
                    reinterpret_cast<Bytef*> ( out.data () ),
                    &size,
                    reinterpret_cast<const Bytef*> ( data.constData () ),
                    uLong ( length ),
                    1
                ) != Z_OK )
            return -1;
        packed += size;
    }
    return int ( packed * 100 / ( count * length ) );
}

QString detail::sevenMethod ( const QString& path, qint64 bytes, int level, int workers, SevenPages* plan )
{
    if ( plan )
        *plan = SevenPages::Encode;
    if ( bytes < 128 * MiB || workers < 2 || ( level != 5 && level != 9 ) )
        return {};

    // A good short-distance compression ratio alone cannot tell whether a
    // smaller dictionary would discard references to earlier snapshots.
    const int ratio = sampleRatio ( path, bytes );
    if ( ratio <= 10 )
        return {};
    QFile in ( path );
    if ( !in.open ( QIODevice::ReadOnly ) || in.size () != bytes )
        return {};
    constexpr int       samples = 32, span = 32 * 1024;
    QHash<quint32, int> pages;
    QHash<quint64, int> words;
    constexpr int       capacity = 3 * ( samples * 64 + 2048 );
    pages.reserve ( capacity );
    words.reserve ( capacity );
    int        distant = 0, shared = 0, window = 0, flat = 0;
    const auto repeated = [ & ] ( int& first )
    {
        if ( !first )
            first = window;
        if ( first < 0 || first == window )
            return 0;
        first = -1;
        return 1;
    };
    bool       text = true;
    const auto last = bytes / MiB - samples;
    for ( const qint64 start : { qint64 ( 0 ), last / 2, last } )
    {
        for ( int i = 0; i < samples; ++i )
        {
            // Scan one continuous MiB in each region, then 32 KiB per MiB.
            // The first scan covers all alignments, including snapshots that
            // moved by more than the length of a short sample.
            const auto offset = ( start + i ) * MiB;
            if ( !in.seek ( offset ) )
                return {};
            const int  length = i ? span : int ( MiB );
            const auto data   = in.read ( length );
            if ( data.size () != length )
                return {};
            ++window;
            text &= !data.contains ( '\0' );
            if ( plan )
                flat += flatHistogram ( reinterpret_cast<const uchar*> ( data.constData () ), 1024 );
            int anchors = 0;
            for ( int j = 0; j <= length - 64 && anchors < length / 256; ++j )
            {
                const auto* p = data.constData () + j;
                // Select roughly one anchor per 512 bytes, with a hard cap
                // on work in repetitive data. Count each distinct span once.
                if ( ( qFromLittleEndian<quint32> ( p ) * 2654435761u >> 23 ) != 1 )
                    continue;
                ++anchors;
                distant += repeated ( pages[ libdeflate_crc32 ( 0, p, 64 ) ] );
                shared += repeated ( words[ qFromLittleEndian<quint64> ( p ) ] );
            }
        }
    }
    const bool longRange = distant >= samples * 3;
    if ( longRange && level == 9 )
        return {}; // Retain the full ultra dictionary for distant matches.

    // Balance both encoding (two threads per match finder) and decoding
    // (one thread per chunk), with room to decode several chunks at once.
    // Always enforce c <= 4*d so both AstraZip and Ark/7-Zip decode in parallel.
    const auto sizing = [ = ] ( qint64 target )
    {
        const auto waves = 1 + ( bytes - 1 ) / ( workers * 2 * target * MiB );
        return 1 + ( bytes - 1 ) / ( waves * workers * 2 * MiB );
    };
    const auto withDict = [] ( qint64 chunk, qint64 minDict )
    {
        return std::max ( minDict, ( chunk + 3 ) / 4 );
    };
    // Longer ranges need room for both the old snapshot and its new copy.
    if ( longRange )
        return QStringLiteral ( "LZMA2:c=64m:d=32m:mc=4" );
    if ( text )
    {
        const qint64 chunk = sizing ( 32 );
        const qint64 dict  = withDict ( chunk, level == 9 ? 16 : 8 );
        return QString ( "LZMA2:c=%1m:d=%2m:fb=64:pb=0:lc=4:mc=%3" )
            .arg ( chunk )
            .arg ( dict )
            .arg ( level == 9 ? 16 : 8 );
    }
    // Object code and structured records often repeat short sequences across
    // megabytes without repeating whole pages. Keep a full search dictionary.
    if ( shared >= samples * 3 )
    {
        // Structured images may embed already-compressed extents. Retain the
        // full dictionary and two-thread match finder for ordinary regions.
        if ( plan && flat * 8 >= window )
        {
            *plan = SevenPages::Structured;
            if ( bytes >= 1024 * MiB && workers >= 4 )
            {
                // At the normal level keep the history of one whole block.
                // The caller reduces the dictionary on memory-limited hosts.
                return level == 9 ? QStringLiteral ( "LZMA2:c=128m:d=48m:fb=128:lc=4:pb=3:mc=32" )
                                  : QStringLiteral ( "LZMA2:c=64m:d=64m:fb=96:lc=4:pb=3:mc=8" );
            }
        }
        return QString ( "LZMA2:c=32m:d=32m:fb=128:lc=4:" ) + ( level == 9 ? "mc=32" : "mc=24:pb=3" );
    }
    if ( ratio < 42 )
    {
        const qint64 chunk = sizing ( 32 );
        const qint64 dict  = withDict ( chunk, level == 9 ? 16 : 8 );
        return QString ( "LZMA2:c=%1m:d=%2m:mc=%3" ).arg ( chunk ).arg ( dict ).arg ( level == 9 ? 16 : 8 );
    }
    // A poor short-range ratio does not imply random bytes. When all the
    // sampled pages are biased, the sparse chain rarely skips work and can
    // spend more time searching than a binary tree with a full block history.
    if ( plan && !flat )
    {
        return level == 9 ? QStringLiteral ( "LZMA2:c=32m:d=32m:fb=128:lc=4:pb=3:mc=32" )
                          : QStringLiteral ( "LZMA2:c=32m:d=32m:fb=64:lc=4:pb=3:mc=12" );
    }
    // On large inputs use 32 MiB resets for direct parallel output. Keep the
    // smaller working set for normal mode with a low CPU or memory budget.
    // Stay within four dictionaries per reset for other parallel readers.
    if ( plan )
        *plan = SevenPages::Mixed;
    const auto chunk = bytes > 1024 * MiB ? qint64 ( level == 9 || workers >= 4 ? 32 : 16 ) : sizing ( 64 );
    return QString ( "LZMA2:c=%1m:d=%2m:fb=128:lc=4:pb=3" ).arg ( chunk ).arg ( withDict ( chunk, 1 ) )
         + ( level == 9 ? "" : ":mc=8" );
}

namespace
{
bool independentBinary ( const QByteArray& data, QSet<quint64>& anchors )
{
    // Test each file separately: one compressible item can disappear in a
    // joint trial of 32 mostly random prefixes, depending on their order.
    if ( data.size () < 256 || data.isValidUtf8 () )
        return false;
    const auto length = uLong ( data.size () );
    uLongf     size   = compressBound ( length );
    QByteArray out ( size, Qt::Uninitialized );
    if ( compress2 (
             reinterpret_cast<Bytef*> ( out.data () ),
             &size,
             reinterpret_cast<const Bytef*> ( data.constData () ),
             length,
             1
         ) != Z_OK
         || size * 100 <= length * 99 )
        return false;
    // Content-selected anchors catch displaced copies across the full sample,
    // including matches beyond a DEFLATE window. A false hit only keeps solid.
    for ( qsizetype i = 0; i + 8 <= data.size (); ++i )
    {
        const auto* p = data.constData () + i;
        if ( ( qFromLittleEndian<quint32> ( p ) * 2654435761u >> 25 ) != 1 )
            continue;
        const auto key = qFromLittleEndian<quint64> ( p );
        if ( anchors.contains ( key ) )
            return false;
        anchors.insert ( key );
    }
    return true;
}
} // namespace

QString detail::documentMethod ( const QHash<qint64, QStringList>& samples, qint64 bytes, qsizetype files, int level )
{
    const QString solid = level == 9 ? QString{} : QStringLiteral ( "LZMA2:mc=8" );
    if ( bytes < 4 * MiB || samples.size () < 8 )
        return solid;
    bool          text = true;
    bool          binary = files >= 2048 && bytes >= 8 * MiB && bytes / files <= 16 * 1024 && samples.size () == 16;
    qsizetype     probed = 0, repeatedBytes = 0, repeatedPairs = 0;
    QSet<quint64> anchors;
    for ( auto it = samples.cbegin (); it != samples.cend (); ++it )
    {
        // At most 128 KiB across the whole input. Keep a continuous dictionary
        // when similarly sized files share a prefix, or where the input is mixed.
        QByteArray first;
        for ( const auto& path : it.value () )
        {
            QFile file ( path );
            if ( !file.open ( QIODevice::ReadOnly ) || file.size () != it.key () )
                return solid;
            const auto n    = std::min<qint64> ( it.key (), 4096 );
            const auto part = file.read ( n );
            if ( part.size () != n )
                return solid;
            if ( part == first )
            {
                repeatedBytes += part.size ();
                ++repeatedPairs;
            }
            text &= !part.contains ( '\0' );
            binary = binary && !repeatedBytes && independentBinary ( part, anchors );
            if ( !text && !binary )
                return solid;
            probed += part.size ();
            first = part;
        }
    }
    if ( level == 9 )
    {
        if ( !text || !probed )
            return {};
        if ( repeatedBytes * 64 >= probed )
            return QStringLiteral ( "LZMA2:mc=64:fb=128:pb=0:lc=4" );
        // Give related sources a longer shared history. A modest search
        // limit keeps the final solid block from dominating total time.
        return QStringLiteral ( "LZMA2:c=16m:d=16m:mc=48:fb=128:pb=0:lc=4" );
    }
    if ( !text )
        return probed >= 16 * 1024 ? QStringLiteral ( "LZMA2:c=1m:d=1m:mc=8" ) : solid;
    // A single duplicated header in an otherwise varied tree does not
    // imply a full snapshot. Keep a longer dictionary per parallel job.
    // Preserve continuous history when several pairs share their prefix
    // or the duplicate accounts for a substantial fraction of the sample.
    if ( repeatedBytes * 64 >= probed )
    {
        if ( repeatedPairs == 1 && repeatedBytes * 8 < probed && bytes >= 12 * MiB )
            return QStringLiteral ( "LZMA2:c=8m:d=8m:mc=48:fb=128:pb=0:lc=4" );
        return QStringLiteral ( "LZMA2:mc=8:fb=128:pb=0:lc=4:mf=bt3" );
    }
    if ( repeatedBytes )
        return bytes >= 12 * MiB ? QStringLiteral ( "LZMA2:c=6m:d=6m:mc=48:fb=128:pb=0:lc=4" )
                                 : QStringLiteral ( "LZMA2:c=4m:d=4m:mc=64:fb=128:pb=0:lc=4" );
    return bytes < 32 * MiB ? QStringLiteral ( "LZMA2:c=2m:d=2m:mc=16:fb=128:pb=0:lc=4" )
                            : QStringLiteral ( "LZMA2:c=4m:d=4m:mc=16:fb=128:pb=0:lc=4" );
}

bool detail::layerName ( const QString& path )
{
    static const QRegularExpression marker ( R"(\AAstraZip-L2-v1-[0-9a-f]{64}\.zip\z)" );
    return marker.match ( path ).hasMatch ();
}

QString Engine::tryAdaptive ( const Pack&, const QStringList&, qint64, const QTemporaryDir&, const QString& )
{
    // AstraZip v2 strictly eliminates AstraZip-L2-v1 double-layer wrapper creation.
    // Every newly created archive is a 100% standard single-layer archive.
    return {};
}

Archive Engine::openAdaptive ( const Archive& outer )
{
    const auto& entry = outer.entries.constFirst ();
    if ( entry.folder || entry.link || entry.encrypted || entry.size < 22 || entry.size > maxIntermediate )
        throw Error{ "自适应压缩层信息无效。", outer.path };
    auto temp = std::make_shared<QTemporaryDir> ( scratchTemplate ( temporaryRoot ) );
    if ( !temp->isValid () )
        throw Error{ "无法创建解压临时目录。", temp->errorString () };
    auto decoder     = *this;
    decoder.copyZone = false;
    decoder.extract ( outer, { temp->path (), {}, Conflict::Skip } );
    const auto path = temp->filePath ( entry.path );
    if ( QFileInfo ( path ).size () != entry.size || layerFile ( path, *this ) != entry.path )
        throw Error{ "自适应压缩层校验失败。", outer.path };
    // Use list, not open: at most one implicit unwrap, even for nested data.
    auto inner = list ( path, {}, 0 );
    if ( inner.format != "zip" || inner.encrypted || inner.volumes != 1 )
        throw Error{ "无效的内层 ZIP。", outer.path };
    detail::unchanged ( outer );
    inner.adaptive  = true;
    inner.cache     = std::move ( temp );
    inner.inner     = path;
    inner.innerSize = inner.size;
    inner.size      = outer.size;
    inner.modified  = outer.modified;
    inner.path      = outer.path;
    inner.format    = outer.format;
    return inner;
}
} // namespace az
