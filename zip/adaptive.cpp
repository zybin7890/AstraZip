#include "adaptive.h"
#include "archive.h"
#include "zip_writer.h"

#include <QCryptographicHash>
#include <QFile>
#include <QRegularExpression>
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
        const int limit = s.threads > 0 ? s.threads : threads;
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
    auto temp = std::make_shared<QTemporaryDir> ();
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
