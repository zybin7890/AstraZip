#include "archive.h"

#include <algorithm>
#include <limits>
#include <numeric>
#include <QDirIterator>
#include <QSet>
#include <QStorageInfo>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace az
{
namespace
{
qint64 availableSpace ( const QString& parent, bool nativeZip )
{
#ifdef Q_OS_WIN
    // Only the quota available to this caller is needed, not the volume metadata.
    ULARGE_INTEGER available{};
    if ( nativeZip
         && GetDiskFreeSpaceExW (
             qUtf16Printable ( QDir::toNativeSeparators ( parent + '/' ) ),
             &available,
             nullptr,
             nullptr
         ) )
        return qint64 ( std::min<quint64> ( available.QuadPart, std::numeric_limits<qint64>::max () ) );
#else
    Q_UNUSED ( nativeZip )
#endif
    const QStorageInfo disk ( parent );
    return disk.isValid () && disk.isReady () ? disk.bytesAvailable () : -1;
}

QList<int> selectedItems ( const Archive& a, const QStringList& names )
{
    QList<int> indices;
    if ( names.isEmpty () )
    {
        indices.resize ( a.entries.size () );
        std::iota ( indices.begin (), indices.end (), 0 );
        return indices;
    }
    for ( const auto& name : names )
    {
        a.entry ( name );
        indices.append ( a.index.value ( name ) );
    }
    for ( qsizetype i = 0; i < indices.size (); ++i )
    {
        const auto& e = a.entries.at ( indices.at ( i ) );
        if ( e.folder )
            indices.append ( a.children.value ( e.path ) );
    }
    return indices;
}

void verifyTree ( const Archive& a, const QList<int>& indices, const QString& root, const Engine& engine )
{
    // The external codec writes into an empty private directory. Only publish a
    // verified set of ordinary files and directories with the expected sizes.
    QSet<int>    required ( indices.cbegin (), indices.cend () );
    QDirIterator it (
        root,
        QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden | QDir::System,
        QDirIterator::Subdirectories
    );
    while ( it.hasNext () )
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const QFileInfo file = it.nextFileInfo ();
        const auto      path = file.filePath ().mid ( root.size () + 1 );
        const auto      id   = a.index.value ( path, -1 );
        if ( id < 0 || detail::linked ( file ) || ( !file.isDir () && !file.isFile () ) )
            throw Error{ "解压结果含有未预期的路径或链接。", path };
        const auto& e = a.entries.at ( id );
        if ( file.isDir () != e.folder || ( !e.folder && e.size >= 0 && file.size () != e.size ) )
            throw Error{ "解压结果和压缩目录不符。", path };
        if ( !required.remove ( id ) && !file.isDir () )
            throw Error{ "解压结果超出选定范围。", path };
    }
    if ( !required.isEmpty () )
        throw Error{ "未能解出所选内容。", a.entries.at ( *required.cbegin () ).path };
}

struct Move
{
    QString from, to;
    QString backup;
};

QString nextName ( const QString& path, const QString& dir, const Archive& a, QSet<QString>& reserved )
{
    const QFileInfo info ( path );
    const auto      ext  = info.suffix ().isEmpty () ? QString () : "." + info.suffix ();
    const QString   stem = path.left ( path.size () - ext.size () );
    for ( int n = 2; n < 100000; ++n )
    {
        const auto candidate = stem + " (" + QString::number ( n ) + ")" + ext;
        const auto key       = candidate.toCaseFolded ();
        const auto rel       = candidate.mid ( dir.size () + ( dir.endsWith ( '/' ) ? 0 : 1 ) );
        if ( !QFileInfo::exists ( candidate ) && !detail::linked ( QFileInfo ( candidate ) )
             && !a.index.contains ( rel ) && !reserved.contains ( key ) )
        {
            reserved.insert ( key );
            return candidate;
        }
    }
    throw Error{ "无法分配不重名的文件名。", path };
}

Unpacked merge (
    const Archive&     a,
    const Unpack&      opts,
    QTemporaryDir&     stage,
    const QString&     target,
    const QStringList& roots,
    int                files,
    const Engine&      engine
)
{
    Unpacked result;
    result.written = files;
    if ( !QFileInfo::exists ( target ) )
    {
        if ( !QDir ().rename ( stage.path (), target ) )
            throw Error{ "无法将临时目录移至目标位置。", target };
        stage.setAutoRemove ( false );
        for ( const auto& root : roots )
            result.roots.append ( QDir ( target ).filePath ( root ) );
        return result;
    }

    // Plan the complete merge before moving anything. New subtrees are moved
    // as a unit, with no second pass over the file contents.
    QList<Move>   plan;
    QSet<QString> reserved;
    auto          check = [ & ]
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
    };
    std::unique_ptr<QTemporaryDir> backup;
    auto                           visit = [ & ] ( auto&& self, const QString& src, QString dst, bool root ) -> void
    {
        check ();
        const QFileInfo existing ( dst );
        if ( detail::linked ( existing ) )
            throw Error{ "目标中发现链接，已停止写入。", dst };
        QString old;
        if ( existing.exists () )
        {
            const QFileInfo incoming ( src );
            if ( existing.isDir () && incoming.isDir () )
            {
                if ( root )
                    result.roots << dst;
                const auto children = QDir ( src ).entryList (
                    QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::System | QDir::Hidden,
                    QDir::NoSort
                );
                for ( const auto& child : children )
                    self ( self, src + '/' + child, dst + '/' + child, false );
                return;
            }
            if ( opts.conflict == Conflict::Skip && incoming.isFile () )
            {
                ++result.skipped;
                --result.written;
                return;
            }
            if ( opts.conflict == Conflict::Rename )
            {
                dst = nextName ( dst, target, a, reserved );
                ++result.renamed;
            }
            else if ( !incoming.isFile () || !existing.isFile () )
            {
                throw Error{ "文件与目录同名，请改用自动重命名。", dst };
            }
            else
            {
                if ( existing == QFileInfo ( a.path ) )
                    throw Error{ "不能覆盖正在读取的压缩包。", dst };
                if ( !backup )
                {
                    backup = std::make_unique<QTemporaryDir> ( QDir ( target ).filePath ( ".astrazip-undo-XXXXXX" ) );
                    if ( !backup->isValid () )
                        throw Error{ "无法创建回滚目录。", backup->errorString () };
                }
                old = backup->filePath ( QString::number ( plan.size () ) );
            }
        }
        if ( root )
            result.roots << dst;
        plan.append ( { src, dst, old } );
    };
    for ( const auto& root : roots )
        visit ( visit, stage.filePath ( root ), QDir ( target ).filePath ( root ), true );

    qsizetype done     = 0;
    bool      oldMoved = false;
    try
    {
        for ( ; done < plan.size (); ++done )
        {
            check ();
            const auto& m = plan.at ( done );
            oldMoved      = !m.backup.isEmpty () && QDir ().rename ( m.to, m.backup );
            if ( ( !m.backup.isEmpty () && !oldMoved ) || !QDir ().rename ( m.from, m.to ) )
                throw Error{ "无法写入目标，正在撤销本次解压。", m.to };
            oldMoved = false;
        }
    }
    catch ( ... )
    {
        bool restored = true;
        if ( oldMoved )
            restored = QDir ().rename ( plan.at ( done ).backup, plan.at ( done ).to );
        while ( done > 0 )
        {
            const auto& m = plan.at ( --done );
            restored &= QDir ().rename ( m.to, m.from );
            if ( !m.backup.isEmpty () )
                restored &= QDir ().rename ( m.backup, m.to );
        }
        if ( !restored && backup )
        {
            backup->setAutoRemove ( false );
            throw Error{ "回滚时有文件被占用，请从此处取回原文件。", backup->path () };
        }
        if ( !restored )
            throw Error{ "回滚时有文件被占用，部分解压结果可能已保留。", target };
        throw;
    }
    return result;
}
} // namespace

void detail::checkSpace ( const QString& directory, qint64 bytes, bool nativeZip )
{
    const auto available = availableSpace ( directory, nativeZip );
    if ( available >= 0 && bytes > available )
        throw Error{ "可用空间不足。", "需要 " + formatSize ( bytes ) + "，可用 " + formatSize ( available ) };
}

Unpacked Engine::extract ( const Archive& a, const Unpack& opts, const QString& password )
{
    detail::unchanged ( a );
    if ( opts.destination.trimmed ().isEmpty () )
        throw Error{ "请选择解压位置。" };
    notify ( "正在检查解压位置" );
    const QString target   = QDir::cleanPath ( QFileInfo ( opts.destination ).absoluteFilePath () );
    const auto    selected = compactSelection ( opts.selection );
    const auto    indices  = selectedItems ( a, selected );
    if ( indices.isEmpty () )
        throw Error{ "压缩包中没有可解压的项目。" };
    QSet<QString> roots;
    qint64        bytes = 0;
    int           files = 0;
    for ( int i : indices )
    {
        const Entry& entry = a.entries.at ( i );
        if ( !entry.folder )
        {
            if ( entry.encrypted && password.isEmpty () )
                throw Error{ "请输入压缩包密码。", {}, Error::Password };
            bytes += std::max ( qint64 ( 0 ), entry.size );
            ++files;
        }
        roots.insert ( entry.path.section ( '/', 0, 0 ) );
    }
    const QFileInfo info ( target );
    if ( detail::linked ( info ) || ( info.exists () && !info.isDir () ) )
        throw Error{ "请选择普通文件夹作为目标。", target };
    const QString parent = info.exists () ? target : info.absolutePath ();
    detail::ensureDirectory ( parent );
    detail::checkSpace ( parent, bytes, a.nativeZip );
    QTemporaryDir stage ( QDir ( parent ).filePath ( ".astrazip-XXXXXX" ) );
    if ( !stage.isValid () )
        throw Error{ "无法在目标磁盘创建临时目录。", stage.errorString () };
    int streamed = 0;
    if ( a.nativeZip )
    {
        notify ( "正在并行解压 ZIP" );
        streamed = detail::unpackZip ( a, indices, stage.path (), *this );
    }
    else if ( a.extra || a.zpaq )
    {
        notify ( "正在解压 " + a.name () );
        if ( a.zpaq )
            detail::processZpaq ( a, *this, indices, stage.path () );
        else
            detail::processExtra ( a, *this, indices, stage.path () );
        notify ( "正在核对文件列表" );
        verifyTree ( a, indices, stage.path (), *this );
    }
    else if ( a.alzip )
    {
        notify ( "正在解压 " + a.name () );
        detail::processAlzip ( a, *this, indices, stage.path () );
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    }
    else if (
        a.nativeSeven && !forceExternal && !threads && password.isEmpty () && selected.isEmpty ()
        && detail::unpackSeven ( a, stage.path (), *this )
    )
    {
        notify ( "正在核对文件列表" );
        verifyTree ( a, indices, stage.path (), *this );
#endif
    }
    else
    {
        notify ( "正在解压 " + a.name () );
        // One process and one codec invocation even for a selection in a solid archive.
        QStringList args{ "x", "-mmt=on", "-aoa", "-y", "-snl-", "-snh-", "-sns-", "-o" + stage.path () };
        if ( threads > 0 )
            args[ 1 ] = "-mmt=" + QString::number ( threads );
        args += detail::readFlags ( a.readCodepage () );
        std::unique_ptr<QTemporaryDir> names;
        if ( !selected.isEmpty () )
        {
            names = std::make_unique<QTemporaryDir> ();
            if ( !names->isValid () )
                throw Error{ "无法创建选区清单。", names->errorString () };
            detail::writeNames ( names->filePath ( "selection.txt" ), selected );
            args << "-i@" + names->filePath ( "selection.txt" );
        }
        std::unique_ptr<QTemporaryDir> scratch;
        args << "--" << detail::externalSource ( a, scratch );
        command ( args, password );
        notify ( "正在核对文件列表" );
        verifyTree ( a, indices, stage.path (), *this );
    }
    if ( opts.scan )
        scanFiles ( stage.path (), a, indices );
    if ( copyZone )
        detail::markOrigin ( a, indices, stage.path () );
    detail::unchanged ( a );
    notify ( "正在保存到目标文件夹", 100 );
    auto result            = merge ( a, opts, stage, target, roots.values (), files, *this );
    result.streamedDeflate = streamed;
    return result;
}

QList<MemberDigest> Engine::memberDigests (
    const Archive&     archive,
    const QStringList& selection,
    const QString&     password
)
{
    if ( selection.isEmpty () )
        return {};
    check ();
    QTemporaryDir scratch;
    if ( !scratch.isValid () )
        throw Error{ "无法创建临时目录。", scratch.errorString () };

    const auto names = compactSelection ( selection );
    const auto root  = scratch.filePath ( "files" );
    // One extraction for the entire selection, including solid archives. Reuse
    // normal path, size, free-space and integrity checks before reading any file.
    Engine worker   = *this;
    worker.progress = [ this ] ( int percent, const QString& label )
    {
        notify ( label, percent < 0 ? -1 : percent / 2 );
    };
    worker.extract ( archive, { root, names, Conflict::Skip }, password );

    const auto          indices = selectedItems ( archive, names );
    QList<MemberDigest> rows;
    rows.reserve ( indices.size () );
    int last        = -1;
    worker.progress = [ & ] ( int percent, const QString& )
    {
        const int total = 50 + int ( ( rows.size () * 100LL + percent ) / ( 2 * indices.size () ) );
        if ( total != last )
        {
            notify ( "正在计算校验值", total );
            last = total;
        }
    };
    for ( int index : indices )
    {
        check ();
        const auto& entry = archive.entries.at ( index );
        if ( entry.folder )
            rows.append ( { entry.path + '/', -1, {} } );
        else
        {
            const auto file   = QDir ( root ).filePath ( entry.path );
            auto       digest = worker.fileDigest ( file, true );
            digest.crc32      = digest.crc32.toLower ();
            rows.append (
                { entry.path, entry.size >= 0 ? entry.size : QFileInfo ( file ).size (), std::move ( digest ) }
            );
        }
    }
    notify ( "校验和计算完成", 100 );
    return rows;
}
} // namespace az
