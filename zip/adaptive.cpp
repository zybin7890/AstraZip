#include "adaptive.h"
#include "archive.h"
#include "zip_writer.h"

#include <QCryptographicHash>
#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QtEndian>
#include <libdeflate.h>
#include <zlib.h>

namespace az
{
namespace
{
constexpr qint64 MiB = 1024 * 1024;
constexpr qint64 minInput = 16 * MiB;
// Opening a wrapper materializes this one intermediate ZIP, never the original
// files. Apply the same bound when creating it and before decoding it.
constexpr qint64 maxIntermediate = 256 * MiB;

QString layerFile ( const QString& path, const Engine& engine )
{
    QFile in ( path );
    if ( !in.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法读取内层 ZIP。", in.errorString () };
    QCryptographicHash hash ( QCryptographicHash::Sha256 );
    QByteArray buffer ( MiB, Qt::Uninitialized );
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

// Probe at most 192 KiB. A cheap sample can reject a trial but never decides
// the final size: that comparison uses the two complete archives on disk.
int detail::sampleRatio ( const QString& path, qint64 bytes )
{
    QFile in ( path );
    if ( !in.open ( QIODevice::ReadOnly ) || in.size () != bytes || bytes <= 0 )
        return -1;
    const auto length = std::min<qint64> ( bytes, 64 * 1024 );
    const int count = bytes >= length * 3 ? 3 : 1;
    QByteArray out ( compressBound ( uLong ( length ) ), Qt::Uninitialized );
    qint64 packed = 0;
    for ( int i = 0; i < count; ++i )
    {
        if ( !in.seek ( i * ( ( bytes - length ) / 2 ) ) )
            return -1;
        const auto data = in.read ( length );
        uLongf size = uLongf ( out.size () );
        if ( data.size () != length ||
             compress2 ( reinterpret_cast<Bytef*> ( out.data () ), &size,
                         reinterpret_cast<const Bytef*> ( data.constData () ), uLong ( length ), 1 ) != Z_OK )
            return -1;
        packed += size;
    }
    return int ( packed * 100 / ( count * length ) );
}

QString detail::sevenMethod ( const QString& path, qint64 bytes, int level, int workers )
{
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
    constexpr int samples = 32, span = 32 * 1024;
    QHash<quint32, int> pages;
    QHash<quint64, int> words;
    constexpr int capacity = 3 * ( samples * 64 + 2048 );
    pages.reserve ( capacity );
    words.reserve ( capacity );
    int distant = 0, shared = 0, window = 0;
    const auto repeated = [&] ( int& first ) {
        if ( !first )
            first = window;
        if ( first < 0 || first == window )
            return 0;
        first = -1;
        return 1;
    };
    bool text = true;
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
            const int length = i ? span : int ( MiB );
            const auto data = in.read ( length );
            if ( data.size () != length )
                return {};
            ++window;
            text &= !data.contains ( '\0' );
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
    const auto sizing = [=] ( int target ) {
        const auto waves = 1 + ( bytes - 1 ) / ( workers * 2 * target * MiB );
        return 1 + ( bytes - 1 ) / ( waves * workers * 2 * MiB );
    };
    if ( longRange )
        return "LZMA2:c=32m:mc=4";
    if ( text )
        return QString ( "LZMA2:c=%1m:fb=64:pb=0:lc=4:" ).arg ( sizing ( 32 ) )
               + ( level == 9 ? "d=16m:mc=16" : "d=8m:mc=8" );
    // Object code and structured records often repeat short sequences across
    // megabytes without repeating whole pages. Keep a full search dictionary.
    if ( shared >= samples * 3 )
        return QString ( "LZMA2:c=32m:d=32m:fb=128:lc=4:" )
               + ( level == 9 ? "mc=32" : "mc=24:pb=3" );
    if ( ratio < 42 )
        return QString ( "LZMA2:c=%1m:" ).arg ( sizing ( 32 ) )
               + ( level == 9 ? "d=16m:mc=16" : "d=8m:mc=8" );
    // For large outputs, the normal preset keeps a full wave and spare
    // buffers in the default decoder workspace. The ultra preset favors
    // fewer dictionary resets and a longer search history instead.
    // Keep the reset distance within four dictionaries: smaller dictionaries
    // can force other 7z readers back to single-threaded decoding.
    const auto chunk = bytes > 1024 * MiB ? qint64 ( level == 9 ? 128 : 16 ) : sizing ( 64 );
    return QString ( "LZMA2:c=%1m:d=%2m:fb=128:lc=4:pb=3" ).arg ( chunk ).arg ( ( chunk + 3 ) / 4 )
           + ( level == 9 ? "" : ":mc=8" );
}

QString detail::documentMethod ( const QHash<qint64, QStringList>& samples, qint64 bytes )
{
    const QString solid = QStringLiteral ( "LZMA2:mc=8" );
    if ( bytes < 4 * MiB || samples.size () < 8 )
        return solid;
    bool duplicateText = false;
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
            const auto n = std::min<qint64> ( it.key (), 4096 );
            const auto part = file.read ( n );
            if ( part.size () != n || part.contains ( '\0' ) )
                return solid;
            duplicateText |= part == first;
            first = part;
        }
    }
    if ( duplicateText )
        return QStringLiteral ( "LZMA2:mc=8:fb=128:pb=0:lc=4:mf=bt3" );
    return bytes < 32 * MiB ? QStringLiteral ( "LZMA2:c=2m:d=2m:mc=16:fb=128:pb=0:lc=4" )
                            : QStringLiteral ( "LZMA2:c=4m:d=4m:mc=16:fb=128:pb=0:lc=4" );
}

bool detail::layerName ( const QString& path )
{
    static const QRegularExpression marker ( R"(\AAstraZip-L2-v1-[0-9a-f]{64}\.zip\z)" );
    return marker.match ( path ).hasMatch ();
}

QString Engine::tryAdaptive ( const Pack& s, const QStringList& inputs, qint64 bytes,
                              const QTemporaryDir& temp, const QString& first )
{
    const bool seven = s.format == "7z";
    if ( bytes < minInput || forceExternal || !s.method.isEmpty () || s.level == 0 || s.volumeMiB ||
         !s.excludedSuffixes.isEmpty () || ( !seven && s.forceZip64 ) ||
         !s.password.isEmpty () || !s.comment.isEmpty () || !s.utf8 ||
         ( !seven && s.format != "zip" ) || !s.path.endsWith ( "." + s.format, Qt::CaseInsensitive ) )
        return {};

    Pack layer = s;
    layer.format = "zip";
    // For .7z, do not pay for a ZIP pass on ordinary files. Keep the user's
    // selected outer format even when the trial is discarded.
    if ( seven )
    {
        if ( !s.solid || inputs.size () != 1 || !QFileInfo ( inputs.first () ).isFile () )
            return {};
        const int ratio = detail::sampleRatio ( inputs.first (), bytes );
        if ( ratio < 0 || ratio > 10 )
            return {};
        check ();
        if ( !detail::writeFastZip ( first, inputs, layer, *this ) )
            return {};
    }

    const auto size = QFileInfo ( first ).size ();
    if ( size < 4096 || size > maxIntermediate || size > bytes / 3 )
        return {};
    const int ratio = detail::sampleRatio ( first, size );
    if ( ratio < 0 || ratio > ( seven ? 40 : 85 ) )
        return {};

    check ();
    notify ( "正在比较二次压缩效果" );
    const auto name = layerFile ( first, *this );
    const auto source = temp.filePath ( name );
    if ( !QFile::rename ( first, source ) )
        return {};
    const auto trial = temp.filePath ( "adaptive." + s.format );
    if ( seven )
    {
        const int limit = s.threads > 0 || s.independentThreads ? s.threads : threads;
        command ( { "a", "-t7z", "-mx=" + QString::number ( s.level ),
                    limit > 0 ? "-mmt=" + QString::number ( limit ) : QStringLiteral ( "-mmt=on" ),
                    "-sse", "--", trial, name }, {}, temp.path () );
    }
    else if ( !detail::writeFastZip ( trial, { source }, layer, *this ) )
        throw Error{ "无法创建外层 ZIP。" };

    const auto packed = QFileInfo ( trial ).size ();
    if ( packed > 0 && size - packed >= 4096 && packed * 100 <= size * ( seven ? 10 : 85 )
         && ( !seven || packed <= bytes / 1024 ) )
        return trial;
    if ( !seven && !QFile::rename ( source, first ) )
        throw Error{ "无法恢复单层 ZIP。" };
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
    auto decoder = *this;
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
    inner.adaptive = true;
    inner.cache = std::move ( temp );
    inner.inner = path;
    inner.innerSize = inner.size;
    inner.size = outer.size;
    inner.modified = outer.modified;
    inner.path = outer.path;
    inner.format = outer.format;
    return inner;
}
} // namespace az
