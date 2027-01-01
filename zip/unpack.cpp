#include "archive.h"
#include "tar_links.h"
#include "worker_cpu.h"
#include "xz_reader.h"

#include <algorithm>
#include <limits>
#include <numeric>
#include <QBitArray>
#include <QDirIterator>
#include <QSet>
#include <QStorageInfo>
#ifdef Q_OS_WIN
#include <QScopeGuard>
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

#ifdef Q_OS_WIN
QString nativePath ( const QString& path )
{
    auto name = QDir::toNativeSeparators ( path );
    if ( !name.startsWith ( "\\\\?\\" ) )
        name = name.startsWith ( "\\\\" ) ? "\\\\?\\UNC\\" + name.mid ( 2 ) : "\\\\?\\" + name;
    return name;
}

DWORD attributes ( const QString& path )
{
    const auto name  = nativePath ( path );
    const auto flags = GetFileAttributesW ( reinterpret_cast<LPCWSTR> ( name.utf16 () ) );
    if ( flags == INVALID_FILE_ATTRIBUTES )
    {
        const auto error = GetLastError ();
        if ( error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND )
            throw Error{ "无法检查路径。", path };
    }
    return flags;
}
#endif

bool moveNew ( const QString& src, const QString& dst, const Engine* publishing = nullptr )
{
#ifdef Q_OS_WIN
    // Staging and undo directories are on the destination volume. Do not
    // replace a late arrival or fall back to copying during a failed move.
    const auto from = nativePath ( src ), to = nativePath ( dst );
    for ( DWORD wait = 8;; wait *= 2 )
    {
        if ( MoveFileExW ( reinterpret_cast<LPCWSTR> ( from.utf16 () ), reinterpret_cast<LPCWSTR> ( to.utf16 () ), 0 ) )
            return true;
        const auto error = GetLastError ();
        if ( !publishing )
            return false;
        // A brief open on any child can deny renaming its directory. Only
        // retry publication of a complete private tree, never a partial merge.
        if ( wait > 128
             || ( error != ERROR_SHARING_VIOLATION && error != ERROR_ACCESS_DENIED && error != ERROR_LOCK_VIOLATION )
             || attributes ( dst ) != INVALID_FILE_ATTRIBUTES )
            throw Error{ "无法将临时目录移至目标位置。", dst + QString ( "\nWindows 错误码 %1" ).arg ( error ) };
        Sleep ( wait );
        if ( publishing->cancelled && publishing->cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
    }
#else
    Q_UNUSED ( publishing )
    return QDir ().rename ( src, dst );
#endif
}

void verifyTree ( const Archive& a, const QList<int>& indices, const QString& root, const Engine& engine )
{
    // The external codec writes into an empty private directory. Only publish a
    // verified set of ordinary files and directories with the expected sizes.
    QBitArray required ( a.entries.size () );
    for ( int i : indices )
        required.setBit ( i );
    auto verify = [ & ] ( const QString& path, bool directory, quint64 size )
    {
        const int id = a.index.value ( path, -1 );
        if ( id < 0 )
            throw Error{ "解压结果含有未预期的路径或链接。", path };
        const auto& e = a.entries.at ( id );
        if ( directory != e.folder || ( !directory && e.size >= 0 && size != quint64 ( e.size ) ) )
            throw Error{ "解压结果和压缩目录不符。", path };
        if ( !required.testBit ( id ) && !directory )
            throw Error{ "解压结果超出选定范围。", path };
        required.clearBit ( id );
        return id;
    };
#ifdef Q_OS_WIN
    // A single directory enumeration already carries the name, full size and
    // reparse information. Do not reopen each file for these same attributes.
    QList<int> pending{ -1 };
    while ( !pending.isEmpty () )
    {
        const int  parent    = pending.takeLast ();
        const auto prefix    = parent < 0 ? QString () : a.entries.at ( parent ).path + '/';
        const auto directory = parent < 0 ? root : root + '/' + a.entries.at ( parent ).path;
        const auto flags     = attributes ( directory );
        if ( !( flags & FILE_ATTRIBUTE_DIRECTORY ) || ( flags & FILE_ATTRIBUTE_REPARSE_POINT ) )
            throw Error{ "无法安全检查解压目录。", directory };
        const auto       pattern = nativePath ( directory + "/*" );
        WIN32_FIND_DATAW record;
        HANDLE           handle = FindFirstFileExW (
            reinterpret_cast<LPCWSTR> ( pattern.utf16 () ),
            FindExInfoBasic,
            &record,
            FindExSearchNameMatch,
            nullptr,
            FIND_FIRST_EX_LARGE_FETCH
        );
        if ( handle == INVALID_HANDLE_VALUE && GetLastError () == ERROR_INVALID_PARAMETER )
            handle = FindFirstFileW ( reinterpret_cast<LPCWSTR> ( pattern.utf16 () ), &record );
        if ( handle == INVALID_HANDLE_VALUE )
        {
            if ( GetLastError () == ERROR_FILE_NOT_FOUND )
                continue;
            throw Error{ "无法读取解压目录。", directory };
        }
        const auto close = qScopeGuard (
            [ handle ]
            {
                FindClose ( handle );
            }
        );
        do
        {
            if ( engine.cancelled && engine.cancelled () )
                throw Error{ "已取消", {}, Error::Cancelled };
            const QStringView name ( static_cast<const wchar_t*> ( record.cFileName ) );
            if ( name == u"." || name == u".." )
                continue;
            QString path = prefix;
            path.append ( name );
            if ( record.dwFileAttributes & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE ) )
                throw Error{ "解压结果含有未预期的路径或链接。", path };
            const bool folder = record.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            const int  id     = verify ( path, folder, quint64 ( record.nFileSizeHigh ) << 32 | record.nFileSizeLow );
            if ( folder )
                pending.append ( id );
        }
        while ( FindNextFileW ( handle, &record ) );
        if ( GetLastError () != ERROR_NO_MORE_FILES )
            throw Error{ "未完整读取解压目录。", directory };
    }
#else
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
        if ( detail::linked ( file ) || ( !file.isDir () && !file.isFile () ) )
            throw Error{ "解压结果含有未预期的路径或链接。", path };
        verify ( path, file.isDir (), file.isDir () ? 0 : quint64 ( file.size () ) );
    }
#endif
    for ( int i : indices )
        if ( required.testBit ( i ) )
            throw Error{ "未能解出所选内容。", a.entries.at ( i ).path };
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
        if ( a.index.contains ( rel ) || reserved.contains ( key ) )
            continue;
#ifdef Q_OS_WIN
        if ( attributes ( candidate ) == INVALID_FILE_ATTRIBUTES )
#else
        if ( !QFileInfo::exists ( candidate ) && !detail::linked ( QFileInfo ( candidate ) ) )
#endif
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
    result.roots.reserve ( roots.size () );
    const QDir output ( target );
#ifdef Q_OS_WIN
    const auto flags = attributes ( target );
    if ( flags != INVALID_FILE_ATTRIBUTES
         && ( !( flags & FILE_ATTRIBUTE_DIRECTORY ) || ( flags & FILE_ATTRIBUTE_REPARSE_POINT ) ) )
        throw Error{ "请选择普通文件夹作为目标。", target };
    if ( flags == INVALID_FILE_ATTRIBUTES )
#else
    if ( !QFileInfo::exists ( target ) )
#endif
    {
        if ( !moveNew ( stage.path (), target, &engine ) )
            throw Error{ "无法将临时目录移至目标位置。", target };
        stage.setAutoRemove ( false );
        for ( const auto& root : roots )
            result.roots.append ( output.filePath ( root ) );
        return result;
    }

    // Plan the complete merge before moving anything. New subtrees are moved
    // as a unit, with no second pass over the file contents.
    QList<Move> plan;
    plan.reserve ( roots.size () );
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
#ifdef Q_OS_WIN
        const auto attributesAtTarget = attributes ( dst );
        if ( attributesAtTarget == INVALID_FILE_ATTRIBUTES )
        {
            if ( root )
                result.roots << dst;
            plan.append ( { src, dst, {} } );
            return;
        }
        if ( attributesAtTarget & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE ) )
            throw Error{ "目标中发现链接，已停止写入。", dst };
#endif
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
            auto conflict = opts.conflict;
            if ( opts.resolveConflict )
            {
                const bool canSkip    = incoming.isFile ();
                const bool canReplace = canSkip && existing.isFile () && existing != QFileInfo ( a.path );
                const auto decision   = opts.resolveConflict ( dst, canSkip, canReplace );
                if ( !decision )
                    throw Error{ "已取消", {}, Error::Cancelled };
                conflict = *decision;
                check ();
            }
            if ( conflict == Conflict::Skip && incoming.isFile () )
            {
                ++result.skipped;
                --result.written;
                return;
            }
            if ( conflict == Conflict::Rename )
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
        visit ( visit, stage.filePath ( root ), output.filePath ( root ), true );

    qsizetype done     = 0;
    bool      oldMoved = false;
    try
    {
        for ( ; done < plan.size (); ++done )
        {
            check ();
            const auto& m = plan.at ( done );
            oldMoved      = !m.backup.isEmpty () && moveNew ( m.to, m.backup );
            if ( ( !m.backup.isEmpty () && !oldMoved ) || !moveNew ( m.from, m.to ) )
                throw Error{ "无法写入目标，正在撤销本次解压。", m.to };
            oldMoved = false;
        }
    }
    catch ( ... )
    {
        bool restored = true;
        if ( oldMoved )
            restored = moveNew ( plan.at ( done ).backup, plan.at ( done ).to );
        while ( done > 0 )
        {
            const auto& m = plan.at ( --done );
            restored &= moveNew ( m.to, m.from );
            if ( !m.backup.isEmpty () )
                restored &= moveNew ( m.backup, m.to );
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

void detail::checkTarPath ( QString path, bool parents )
{
    for ( ;; )
    {
#ifdef Q_OS_WIN
        const auto flags = attributes ( path );
        if ( flags != INVALID_FILE_ATTRIBUTES && ( flags & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE ) ) )
#else
        if ( linked ( QFileInfo ( path ) ) )
#endif
            throw Error{ "TAR 路径经过链接或特殊项目。", path };
        if ( !parents )
            return;
        const auto parent = QFileInfo ( path ).absolutePath ();
        if ( parent == path )
            return;
        path = parent;
    }
}

void detail::checkSpace ( const QString& directory, qint64 bytes, bool nativeZip )
{
    const auto available = availableSpace ( directory, nativeZip );
    if ( available >= 0 && bytes > available )
        throw Error{ "可用空间不足。", "需要 " + formatSize ( bytes ) + "，可用 " + formatSize ( available ) };
}

Unpacked Engine::extract ( const Archive& a, const Unpack& opts, const QString& password )
{
#ifdef Q_OS_WIN
    const detail::WorkerPreference preference;
#endif
    detail::unchanged ( a );
    checkDictionary ( a );
    if ( opts.macNfc && a.nativeZip && a.macNames )
    {
        // Keep the original member names for browsing, editing and preview.
        // Native reads use validated offsets. Only the output index changes,
        // and the ordinary path/collision checks run on it before staging.
        Unpack output = opts;
        output.macNfc = false;
        for ( auto& name : output.selection )
            name = a.entry ( name ).path.normalized ( QString::NormalizationForm_C );
        Archive view = a;
        view.index.clear ();
        view.children.clear ();
        view.files = view.folders = 0;
        view.unpacked             = 0;
        view.entries.clear ();
        view.entries.reserve ( a.entries.size () );
        for ( const auto& item : a.entries )
        {
            if ( item.synthetic )
                continue;
            if ( ( view.entries.size () % 256 == 0 ) && cancelled && cancelled () )
                throw Error{ "已取消", {}, Error::Cancelled };
            view.entries.append ( item );
            view.entries.last ().path = item.path.normalized ( QString::NormalizationForm_C );
        }
        detail::indexEntries ( view );
        return extract ( view, output, password );
    }
    if ( opts.destination.trimmed ().isEmpty () )
        throw Error{ "请选择解压位置。" };
    notify ( "正在检查解压位置" );
    const QString target   = QDir::cleanPath ( QFileInfo ( opts.destination ).absoluteFilePath () );
    const auto    selected = compactSelection ( opts.selection );
    const auto    indices  = selectedItems ( a, selected );
    if ( indices.isEmpty () )
        throw Error{ "压缩包中没有可解压的项目。" };
    QStringList roots;
    if ( selected.isEmpty () )
    {
        // The index already contains each top-level item once, including
        // synthesized directories. Avoid splitting every member path again.
        const auto top = a.children.value ( QString () );
        roots.reserve ( top.size () );
        for ( int i : top )
            roots.append ( a.entries.at ( i ).path );
    }
    else
    {
        QSet<QString> distinct;
        for ( const auto& name : selected )
            distinct.insert ( name.section ( '/', 0, 0 ) );
        roots = distinct.values ();
    }
    qint64 bytes = 0;
    int    files = 0;
    for ( int i : indices )
    {
        const Entry& entry = a.entries.at ( i );
#ifdef Q_OS_WIN
        if ( !longPaths && target.size () + ( target.endsWith ( '/' ) ? 0 : 1 ) + entry.path.size () > 260 )
            throw Error{ "解压路径超过 260 个字符。请选择更短的目标，或在高级设置中允许长路径。", entry.path };
#endif
        if ( !entry.folder )
        {
            if ( entry.encrypted && password.isEmpty () )
                throw Error{ "请输入压缩包密码。", {}, Error::Password };
            bytes += std::max ( qint64 ( 0 ), entry.size );
            ++files;
        }
    }
    const QFileInfo info ( target );
    if ( a.tarHardLinks || a.nativeTar )
        detail::checkTarPath ( target );
    if ( detail::linked ( info ) || ( info.exists () && !info.isDir () ) )
        throw Error{ "请选择普通文件夹作为目标。", target };
    const QString parent = info.exists () ? target : info.absolutePath ();
    detail::ensureDirectory ( parent );
    detail::checkSpace ( parent, bytes, a.nativeZip );
    QTemporaryDir stage ( QDir ( parent ).filePath ( ".astrazip-XXXXXX" ) );
    if ( !stage.isValid () )
        throw Error{ "无法在目标磁盘创建临时目录。", stage.errorString () };
    int streamed = 0, blocks = 0, segments = 0, readers = 0;
    if ( a.nativeZip || a.nativeTar )
    {
        notify ( a.nativeTar ? "正在并行解压 TAR" : "正在并行解压 ZIP" );
        streamed = detail::unpackZipOrTar ( a, indices, stage.path (), *this, &segments );
        if ( a.nativeTar )
            verifyTree ( a, indices, stage.path (), *this );
    }
    else if ( a.format == "xz" && password.isEmpty ()
              && ( blocks = detail::decodeXzBlocks ( a, *this, stage.path () ) ) != 0 )
    {
        notify ( "正在核对文件列表" );
        verifyTree ( a, indices, stage.path (), *this );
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
    }
    else if ( a.tarHardLinks )
    {
        notify ( "正在解压 " + a.name () );
        detail::TarInput tar ( a );
        QByteArray       buffer ( 1024 * 1024, Qt::Uninitialized );
        for ( int index : indices )
        {
            check ();
            const auto& item = a.entries.at ( index );
            const auto  path = stage.filePath ( item.path );
            detail::ensureDirectory ( item.folder ? path : QFileInfo ( path ).absolutePath () );
            if ( item.folder )
                continue;
            tar.seek ( item );
            QFile out ( path );
            if ( !out.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
                throw Error{ "无法创建解压文件。", path };
#ifdef Q_OS_WIN
            if ( preallocate )
                detail::reserveOutput ( out, item.size );
#endif
            for ( qint64 left = item.size; left > 0; )
            {
                check ();
                const auto n = tar.stream.read ( buffer.data (), std::min<qint64> ( buffer.size (), left ) );
                if ( n <= 0 || out.write ( buffer.constData (), n ) != n )
                    throw Error{ "读取 TAR 内容或写入文件失败。", path };
                left -= n;
            }
            if ( !out.flush () )
                throw Error{ "无法写入解压文件。", path };
            if ( item.modifiedMs )
                out.setFileTime (
                    QDateTime::fromMSecsSinceEpoch ( item.modifiedMs ),
                    QFileDevice::FileModificationTime
                );
        }
        notify ( "正在核对文件列表" );
        verifyTree ( a, indices, stage.path (), *this );
#if defined( Q_OS_WIN ) || defined( Q_OS_LINUX )
    }
    else if (
        a.nativeSeven && !forceExternal && password.isEmpty ()
        && detail::unpackSeven ( a, stage.path (), *this, blocks, readers, selected, password )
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
            names = std::make_unique<QTemporaryDir> ( scratchTemplate ( temporaryRoot ) );
            if ( !names->isValid () )
                throw Error{ "无法创建选区清单。", names->errorString () };
            detail::writeNames ( names->filePath ( "selection.txt" ), selected );
            args << "-i@" + names->filePath ( "selection.txt" );
        }
        std::unique_ptr<QTemporaryDir> scratch;
        args << "--" << detail::externalSource ( a, scratch, temporaryRoot );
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
    auto result            = merge ( a, opts, stage, target, roots, files, *this );
    result.streamedDeflate = streamed;
    result.lzma2Blocks     = blocks;
    result.deflateSegments = segments;
    result.rarReaders      = readers;
    return result;
}

QList<MemberDigest> Engine::memberDigests (
    const Archive&     archive,
    const QStringList& selection,
    const QString&     password,
    bool               all
)
{
    if ( archive.entries.isEmpty () || ( !all && selection.isEmpty () ) )
        return {};
    check ();
    QTemporaryDir scratch ( scratchTemplate ( temporaryRoot ) );
    if ( !scratch.isValid () )
        throw Error{ "无法创建临时目录。", scratch.errorString () };

    const auto names = all ? QStringList{} : compactSelection ( selection );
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
        // A folder inferred from its children is not a stored archive member.
        if ( all && entry.synthetic )
            continue;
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
