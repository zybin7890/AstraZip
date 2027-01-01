// Parallel LZMA2 block decoding and pure C/ASM standard 7z container writing.
// Uses the public-domain 7-Zip LZMA SDK directly in-process (zero 7z.exe spawn).
#include "seven_blocks.h"

#include "adaptive.h"
#include "worker_cpu.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <libdeflate.h>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <numeric>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSet>
#include <QStorageInfo>
#include <QStringDecoder>
#include <QtEndian>
#include <QThread>
#include <QThreadPool>
#include <vector>
#include <zlib.h>

#ifdef Q_OS_WIN
// clang-format off
#include <excpt.h>
#include <windows.h>
// clang-format on
#else
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifndef ASTRA_SYSTEM_LZMA2
#include "third_party/lzma/7z.h"
#include "third_party/lzma/7zCrc.h"
#include "third_party/lzma/Lzma2Dec.h"
#endif

#ifdef ASTRA_NATIVE_7Z_ENC
#include "third_party/lzma/7zCrc.h"
#include "lzma_tune.h"
#endif

namespace az::detail
{
#ifdef Q_OS_LINUX
// Only opt in on a readable unified hierarchy. A parent's memory budget
// may be tighter than either the host's or the leaf cgroup's.
qint64 linuxEncoderHeadroom ()
{
    const auto read = [] ( const QString& path )
    {
        QFile file ( path );
        if ( !file.open ( QIODevice::ReadOnly ) )
            return QByteArray{};
        auto data = file.readAll ();
        if ( file.error () != QFileDevice::NoError || !data.endsWith ( '\n' ) )
            return QByteArray{};
        data.chop ( 1 );
        return data;
    };

    quint64 availableKiB = 0;
    for ( const auto& line : read ( "/proc/meminfo" ).split ( '\n' ) )
        if ( line.startsWith ( "MemAvailable:" ) && line.endsWith ( " kB" ) )
            availableKiB = line.simplified ().split ( ' ' ).value ( 1 ).toULongLong ();
    if ( !availableKiB || availableKiB > quint64 ( INT64_MAX ) / 1024 )
        return -1;
    quint64 available = availableKiB * 1024;

    const auto member = read ( "/proc/self/cgroup" );
    if ( !member.startsWith ( "0::/" ) || member.contains ( '\n' ) || !member.isValidUtf8 () )
        return -1;
    const QString root = QStringLiteral ( "/sys/fs/cgroup" );
    QString       path = root + QString::fromUtf8 ( member.mid ( 3 ) );
    if ( path == root + '/' )
        path = root;
    if ( QDir::cleanPath ( path ) != path )
        return -1;
    for ( ;; )
    {
        // The true hierarchy root has no memory limits. A namespace root can.
        if ( path == root && !QFileInfo::exists ( path + "/memory.current" )
             && !QFileInfo::exists ( path + "/memory.max" ) && !QFileInfo::exists ( path + "/memory.high" ) )
            return read ( root + "/cgroup.controllers" ).split ( ' ' ).contains ( "memory" )
                     ? qint64 ( available ) : -1;
        bool          ok   = false;
        const quint64 used = read ( path + "/memory.current" ).toULongLong ( &ok );
        if ( !ok )
            return -1;
        for ( const auto* name : { "/memory.max", "/memory.high" } )
        {
            const auto value = read ( path + name );
            if ( value == "max" )
                continue;
            const quint64 limit = value.toULongLong ( &ok );
            if ( !ok )
                return -1;
            available = std::min ( available, used >= limit ? quint64 ( 0 ) : limit - used );
        }
        if ( path == root )
            return qint64 ( available );
        path.truncate ( path.lastIndexOf ( '/' ) );
    }
}
#endif

namespace
{
constexpr size_t MiB = size_t ( 1 ) << 20;

void checkCancel ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

void initializeCrcTables ()
{
    static std::once_flag tables;
    std::call_once ( tables, CrcGenerateTable );
}

size_t maxDictionaryBytes ( const Engine& engine )
{
    const size_t gib = size_t ( std::clamp ( engine.maxDictionaryGiB, 1, 64 ) );
    return gib * 1024 * MiB;
}

size_t availablePhysicalBytes ()
{
#ifdef Q_OS_WIN
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof ( status );
    if ( GlobalMemoryStatusEx ( &status ) && status.ullAvailPhys > 0 )
        return size_t ( std::min<quint64> ( status.ullAvailPhys, std::numeric_limits<size_t>::max () ) );
#elif defined ( Q_OS_LINUX )
    if ( const qint64 headroom = linuxEncoderHeadroom (); headroom > 0 )
        return size_t ( std::min<quint64> ( quint64 ( headroom ), std::numeric_limits<size_t>::max () ) );
#endif
    return 0;
}

// Track exact allocation sizes with portable max_align_t prefix so ISzAlloc
// respects Options.maxDictionaryGiB (default 12 GiB) without a hardcoded 16 MiB cap.
struct BoundedAlloc : ISzAlloc
{
    size_t              maxSingle = 0;
    size_t              maxTotal  = 0;
    std::atomic<size_t> used{ 0 };

    static constexpr size_t headerSize =
        alignof ( std::max_align_t ) >= sizeof ( size_t ) ? alignof ( std::max_align_t ) : ( sizeof ( size_t ) * 2 );

    BoundedAlloc ( size_t singleLimit, size_t totalLimit )
        : maxSingle ( singleLimit )
        , maxTotal ( totalLimit )
    {
        Alloc = [] ( ISzAllocPtr p, size_t n ) -> void*
        {
            if ( !n )
                return nullptr;
            auto* self = const_cast<BoundedAlloc*> ( static_cast<const BoundedAlloc*> ( p ) );
            if ( n > self->maxSingle || n > std::numeric_limits<size_t>::max () - headerSize )
                return nullptr;
            size_t current = self->used.load ( std::memory_order_relaxed );
            for ( ;; )
            {
                if ( n > self->maxTotal || current > self->maxTotal - n )
                    return nullptr;
                if ( self->used.compare_exchange_weak ( current, current + n, std::memory_order_relaxed ) )
                    break;
            }
            void* raw = std::malloc ( headerSize + n );
            if ( !raw )
            {
                self->used.fetch_sub ( n, std::memory_order_relaxed );
                return nullptr;
            }
            std::memcpy ( raw, &n, sizeof ( n ) );
            return static_cast<unsigned char*> ( raw ) + headerSize;
        };
        Free = [] ( ISzAllocPtr p, void* block )
        {
            if ( !block )
                return;
            auto*  self = const_cast<BoundedAlloc*> ( static_cast<const BoundedAlloc*> ( p ) );
            void*  raw  = static_cast<unsigned char*> ( block ) - headerSize;
            size_t n    = 0;
            std::memcpy ( &n, raw, sizeof ( n ) );
            self->used.fetch_sub ( n, std::memory_order_relaxed );
            std::free ( raw );
        };
    }
};

#ifndef ASTRA_SYSTEM_LZMA2
struct Mapping : ILookInStream
{
    const Byte*    data;
    size_t         size;
    mutable size_t pos = 0;
    Mapping ( const Byte* address, size_t length )
        : data ( address )
        , size ( length )
    {
        Look = [] ( ILookInStreamPtr s, const void** p, size_t* n ) -> SRes
        {
            auto m = static_cast<const Mapping*> ( s );
            *n     = std::min ( *n, m->size - m->pos );
            *p     = m->data + m->pos;
            return SZ_OK;
        };
        Skip = [] ( ILookInStreamPtr s, size_t n ) -> SRes
        {
            auto m = static_cast<const Mapping*> ( s );
            if ( n > m->size - m->pos )
                return SZ_ERROR_INPUT_EOF;
            m->pos += n;
            return SZ_OK;
        };
        Read = [] ( ILookInStreamPtr s, void* p, size_t* n ) -> SRes
        {
            const void* src = nullptr;
            s->Look ( s, &src, n );
            if ( *n )
                std::memcpy ( p, src, *n );
            return s->Skip ( s, *n );
        };
        Seek = [] ( ILookInStreamPtr s, Int64* offset, ESzSeek origin ) -> SRes
        {
            auto        m    = static_cast<const Mapping*> ( s );
            const Int64 base = origin == SZ_SEEK_CUR ? m->pos : origin == SZ_SEEK_END ? m->size : 0;
            if ( *offset < -base || *offset > Int64 ( m->size ) - base )
                return SZ_ERROR_INPUT_EOF;
            *offset += base;
            m->pos = size_t ( *offset );
            return SZ_OK;
        };
    }
};

struct Header
{
    CSzArEx     info;
    ISzAllocPtr alloc;
    explicit Header ( ISzAllocPtr a )
        : alloc ( a )
    {
        SzArEx_Init ( &info );
    }
    ~Header ()
    {
        SzArEx_Free ( &info, alloc );
    }
};

struct Block
{
    const Byte* input;
    size_t      packed, size, offset;
    size_t      stored;
    quint32     crc = 0;
};

// A compressed chunk with a reset probability model does not necessarily
// reset the dictionary. Split only where the SDK reports a new block.
bool plan (
    const Byte*         p,
    size_t              bytes,
    size_t              total,
    std::vector<Block>& blocks,
    const Engine&       engine,
    size_t              maxBlock,
    size_t&             copied
)
{
    CLzma2Dec parser{};
    Lzma2Dec_Init ( &parser );
    size_t pos = 0, start = 0, produced = 0, lastCopied = 0;
    while ( pos < bytes )
    {
        size_t    n     = bytes - pos;
        const int state = Lzma2Dec_Parse ( &parser, total - parser.decoder.dicPos, p + pos, &n, 1 );
        if ( !n || parser.decoder.dicPos > total || parser.decoder.dicPos - produced > maxBlock )
            return false;
        pos += n;
        const bool end = state == LZMA_STATUS_FINISHED_WITH_MARK;
        if ( !end && state != LZMA2_PARSE_STATUS_NEW_BLOCK )
        {
            if ( state != LZMA2_PARSE_STATUS_NEW_CHUNK )
                return false;
            // Both LZMA2 copy controls carry uncompressed data, with or without a reset.
            if ( parser.control == 1 || parser.control == 2 )
                copied += parser.unpackSize;
            continue;
        }
        checkCancel ( engine );
        const size_t stop = pos - ( end ? 0 : 1 );
        if ( stop > start )
        {
            if ( parser.decoder.dicPos <= produced || blocks.size () >= 65536 )
                return false;
            blocks.push_back ( { p + start, stop - start, parser.decoder.dicPos - produced, produced, copied - lastCopied } );
            lastCopied = copied;
            produced = parser.decoder.dicPos;
            start    = stop;
        }
        if ( end )
            return pos == bytes && produced == total && blocks.size () >= 2;
    }
    return false;
}
struct Slot
{
    std::unique_ptr<Byte[]> data;
    QSemaphore              ready;
    quint32                 crc = 0;
    bool                    ok  = false;
};

// An independent block can be much larger than its dictionary. Each worker
// retains either a private ring or a view of the previous dictionary plus
// new output. Only the controller touches QFile and switches views.
struct Window
{
    CLzma2Dec               state{};
    ISzAllocPtr             alloc = nullptr;
    std::unique_ptr<Byte[]> buffer;
    size_t                  index = 0, consumed = 0, produced = 0, start = 0, bytes = 0;
    quint32                 crc     = 0;
    bool                    ok      = false;
    bool                    ioError = false;

    ~Window ()
    {
        if ( alloc )
            Lzma2Dec_FreeProbs ( &state, alloc );
    }
    void reset ( size_t block )
    {
        Lzma2Dec_Init ( &state );
        index    = block;
        consumed = produced = crc = 0;
    }
#if defined( __MINGW64__ ) && defined( __x86_64__ )
    // Keep one call inside the SEH scope. Inlined cold branches can otherwise
    // be emitted beyond the lexical end of MinGW's exception table.
    __attribute__ ( ( noinline, noclone ) )
#endif
    bool step ( const Block& b, bool last )
    {
        auto& d = state.decoder;
        if ( d.dicPos == d.dicBufSize )
            d.dicPos = 0;
        start = d.dicPos;
        bytes = std::min ( d.dicBufSize - start, b.size - produced );
        if ( buffer )
            bytes = std::min ( bytes, 2 * MiB );
        const bool  end = last && produced + bytes == b.size;
        size_t      n   = b.packed - consumed;
        ELzmaStatus status{};
        const auto  rc = Lzma2Dec_DecodeToDic (
            &state,
            start + bytes,
            b.input + consumed,
            &n,
            end ? LZMA_FINISH_END : LZMA_FINISH_ANY,
            &status
        );
        if ( rc != SZ_OK || d.dicPos != start + bytes || n > b.packed - consumed
             || status != ( end ? LZMA_STATUS_FINISHED_WITH_MARK : LZMA_STATUS_NOT_FINISHED ) )
            return false;
        consumed += n;
        produced += bytes;
        crc = libdeflate_crc32 ( crc, d.dic + start, bytes );
        return produced < b.size || consumed == b.packed;
    }
};

// A file mapping can fault after a successful map (e.g. a device I/O
// failure). Guard only the non-throwing decoder and CRC, with all ownership
// and cleanup outside the SEH frame. Never catch access violations.
#if defined( __MINGW64__ ) && defined( __x86_64__ )
extern "C" LONG azSevenIoFilter ( EXCEPTION_POINTERS* info, void* )
{
    return info->ExceptionRecord->ExceptionCode == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER
                                                                           : EXCEPTION_CONTINUE_SEARCH;
}
__attribute__ ( ( noinline, noclone ) )
#endif
void decodeWindow ( Window& w, const Block& b, bool last )
{
#if defined( __MINGW64__ ) && defined( __x86_64__ )
    volatile bool finished          = false;
    __try1 ( azSevenIoFilter ) w.ok = w.step ( b, last );
    finished                        = true;
    __except1 w.ioError             = !finished;
#elif defined( _MSC_VER )
    __try
    {
        w.ok = w.step ( b, last );
    }
    __except ( GetExceptionCode () == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH )
    {
        w.ioError = true;
    }
#else
    w.ok = w.step ( b, last );
#endif
}

int streamSingle (
    const Archive&      a,
    const Engine&       engine,
    const CSzArEx&      h,
    std::vector<Block>& blocks,
    Byte                prop,
    size_t              window,
    int                 count,
    ISzAllocPtr         alloc,
    const SevenWrite&   write,
    const SevenWriteAt& writeAt,
    const SevenStage&   prepare,
    size_t              viewSize,
    int                 privateCount = 0
)
{
    // Keep most reads sequential. Near EOF dispatch the expensive range-coded
    // blocks first, so a last CPU-heavy block cannot hold up every other core.
    // Offsets, end markers and CRC combination still use original block order.
    const size_t tail = std::min ( blocks.size (), size_t ( count ) * 3 );
    const size_t begin = blocks.size () - tail;
    std::vector<size_t> pending ( tail );
    std::iota ( pending.begin (), pending.end (), begin );
    const auto work = [ &blocks ] ( size_t i )
    {
        const auto& b = blocks[ i ];
        return b.packed - std::min ( b.packed, b.stored ) + b.size / 32;
    };
    std::stable_sort ( pending.begin (), pending.end (), [ & ] ( size_t x, size_t y ) { return work ( x ) > work ( y ); } );
    const auto order = [ & ] ( size_t i ) { return i < begin ? i : pending[ i - begin ]; };
    auto workers = std::make_unique<Window[]> ( count );
    for ( int i = 0; i < count; ++i )
    {
        auto& w = workers[ i ];
        w.alloc = alloc;
        if ( Lzma2Dec_AllocateProbs ( &w.state, prop, alloc ) != SZ_OK || w.state.decoder.prop.dicSize > window )
            return 0;
        w.reset ( order ( size_t ( i ) ) );
    }
    // prepare() may have opened the private output even when it cannot map it.
    // After this point finish on the same sink, within the private RAM limit.
    QFile* stage = viewSize ? prepare () : nullptr;
    if ( !stage && privateCount > 0 )
        count = std::min ( count, privateCount );
    size_t               scratch = 0;
    std::atomic<quint32> ready{ 0 };
    QSemaphore           wake;
    // Destruction joins all outstanding slices before releasing any of the
    // dictionaries, the mapped input or the completion signal on any exit.
    QThreadPool pool;
    pool.setMaxThreadCount ( count );
    auto launch = [ & ] ( int i )
    {
        auto& worker = workers[ i ];
        auto& dic    = worker.state.decoder;
        if ( stage && !worker.buffer )
        {
            const auto& b = blocks[ worker.index ];
            // The SDK keeps absolute probability/position state. Rebase only
            // the storage and keep precisely the reachable match history.
            const size_t history = std::min<size_t> ( worker.produced, dic.prop.dicSize );
            // A mapped dictionary never wraps in place. There must be room
            // for new output after the live history, even on a partial view.
            if ( history >= viewSize )
                throw Error{ "7Z 映射窗口无法容纳字典和新数据。", a.path };
            dic.dicPos           = history;
            dic.dicBufSize       = std::min ( viewSize, history + b.size - worker.produced );
            dic.dic = stage->map ( qint64 ( b.offset + worker.produced - history ), qint64 ( dic.dicBufSize ) );
            if ( !dic.dic && worker.produced )
                throw Error{ "无法继续映射解压文件。", a.path };
        }
        if ( !worker.buffer && !dic.dic )
        {
            // A mapped view is backed by the output file. If mapping is
            // unavailable, keep private fallback buffers within the RAM limit.
            if ( window + scratch > size_t ( engine.memoryMiB ) * MiB )
                throw Error{ "可用解压缓冲不足，无法继续写入。" };
            scratch += window;
            worker.buffer  = std::make_unique_for_overwrite<Byte[]> ( window );
            dic.dic        = worker.buffer.get ();
            dic.dicBufSize = window;
        }
        pool.start (
            [ &, i ]
            {
                thread_local const WorkerPreference preference;
                auto& w = workers[ i ];
                decodeWindow ( w, blocks[ w.index ], w.index + 1 == blocks.size () );
                if ( !ready.fetch_or ( quint32 ( 1 ) << i ) )
                    wake.release ();
            }
        );
    };
    for ( int i = 0; i < count; ++i )
        launch ( i );
    size_t next = size_t ( count ), finished = 0, total = 0;
    int    previous = -1;
    while ( finished < blocks.size () )
    {
        while ( !wake.tryAcquire ( 1, 40 ) )
            checkCancel ( engine );
        const auto mask = ready.exchange ( 0 );
        for ( int i = 0; i < count; ++i )
        {
            if ( !( mask & ( quint32 ( 1 ) << i ) ) )
                continue;
            checkCancel ( engine );
            auto& w = workers[ i ];
            if ( w.ioError )
                throw Error{ "解压时发生磁盘读写错误。", a.path };
            if ( !w.ok )
                throw Error{ "LZMA2 数据块损坏。", a.path };
            auto&       b        = blocks[ w.index ];
            const auto  size     = w.bytes;
            const auto  offset   = b.offset + w.produced - size;
            const auto* data     = w.buffer ? reinterpret_cast<const char*> ( w.buffer.get () + w.start ) : nullptr;
            const bool  complete = w.produced == b.size;
            if ( !w.buffer )
            {
                if ( !stage->unmap ( w.state.decoder.dic ) )
                    throw Error{ "无法完成映射写入。", a.path };
                w.state.decoder.dic = nullptr;
            }
            // With room for two spans the next decode can only read this
            // span, even on wrap-around. Do not touch w again until notified.
            const bool overlap = data && writeAt && !complete && window >= 4 * MiB;
            if ( overlap )
                launch ( i );
            if ( writeAt )
                writeAt ( qint64 ( offset ), data, size );
            total += size;
            if ( overlap )
                continue;
            if ( complete )
            {
                b.crc = w.crc;
                ++finished;
                if ( next == blocks.size () )
                    continue;
                w.reset ( order ( next++ ) );
            }
            launch ( i );
        }
        const int percent = int ( 100.0 * total / a.unpacked );
        if ( engine.progress && percent != previous )
            engine.progress ( previous = percent, a.name () );
    }
    checkCancel ( engine );
    quint32 crc = 0;
    for ( const auto& b : blocks )
        crc = crc32_combine ( crc, b.crc, z_off_t ( b.size ) );
    if ( total != size_t ( a.unpacked ) || crc != h.CRCs.Vals[ 0 ]
         || ( SzBitWithVals_Check ( &h.db.FolderCRCs, 0 ) && crc != h.db.FolderCRCs.Vals[ 0 ] ) )
        throw Error{ "7Z 文件长度或 CRC 校验失败。", a.path };
    if ( write )
        write ( 0, nullptr, 0, true );
    return int ( blocks.size () );
}
#endif // !ASTRA_SYSTEM_LZMA2

#ifdef ASTRA_NATIVE_7Z_ENC
QString nativePath ( const QString& path )
{
#ifdef Q_OS_WIN
    auto name = QDir::toNativeSeparators ( path );
    if ( !name.startsWith ( "\\\\?\\" ) )
        name = name.startsWith ( "\\\\" ) ? "\\\\?\\UNC\\" + name.mid ( 2 ) : "\\\\?\\" + name;
    return name;
#else
    return path;
#endif
}

QString caseKey ( const QString& s )
{
    bool ascii = true;
    for ( QChar ch : s )
    {
        if ( ch.unicode () >= 128 )
        {
            ascii = false;
            break;
        }
    }
    if ( ascii )
        return s.toLower ();
    return s.normalized ( QString::NormalizationForm_C ).toCaseFolded ();
}

QString decodeUtf8 ( QByteArrayView bytes )
{
    return QStringDecoder ( QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom ) ( bytes );
}

struct SevenItem
{
    QString path;
    QString rel;
    quint64 size       = 0;
    quint64 mtime      = 0; // Windows FILETIME (100ns since 1601-01-01 UTC)
    quint32 attributes = 0;
    quint32 crc        = 0;
    bool    directory  = false;
#ifndef Q_OS_WIN
    dev_t    device{};
    ino_t    inode{};
    timespec changed{};
#endif
};

#ifdef Q_OS_WIN
quint64 filetimeTicks ( FILETIME ft )
{
    return ( quint64 ( ft.dwHighDateTime ) << 32 ) | ft.dwLowDateTime;
}

template <typename Info>
void fillWinItem ( SevenItem& item, const Info& info )
{
    item.attributes = info.dwFileAttributes;
    if ( item.attributes & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE ) )
        throw Error{ "源文件夹含有链接或特殊项目。", item.path };
    item.directory = ( item.attributes & FILE_ATTRIBUTE_DIRECTORY ) != 0;
    if ( !item.directory )
        item.size = ( quint64 ( info.nFileSizeHigh ) << 32 ) | info.nFileSizeLow;
    item.mtime = filetimeTicks ( info.ftLastWriteTime );
}
#else
quint64 timespecTicks ( const timespec& ts )
{
    return 116444736000000000ULL + quint64 ( ts.tv_sec ) * 10000000ULL + quint64 ( ts.tv_nsec ) / 100ULL;
}

void fillPosixItem ( SevenItem& item )
{
    struct stat st{};
    if ( lstat ( QFile::encodeName ( item.path ).constData (), &st )
         || ( !S_ISDIR ( st.st_mode ) && !S_ISREG ( st.st_mode ) ) )
        throw Error{ "无法读取源文件或目录，或项目是链接。", item.path };
    item.directory  = S_ISDIR ( st.st_mode );
    item.size       = item.directory ? 0 : quint64 ( st.st_size );
    item.device     = st.st_dev;
    item.inode      = st.st_ino;
    item.changed    = st.st_ctim;
    item.mtime      = timespecTicks ( st.st_mtim );
    item.attributes = item.directory ? 0x10u : 0x20u;
    if ( !( st.st_mode & ( S_IWUSR | S_IWGRP | S_IWOTH ) ) )
        item.attributes |= 1u;
}
#endif

bool collectSevenItems (
    std::vector<SevenItem>& items,
    const QStringList&      inputs,
    const Engine&           engine,
    const Pack&             options
)
{
    QSet<QString>       names;
    std::vector<size_t> pending;
    auto                append = [ & ] ( SevenItem item, const QString& relative )
    {
        checkCancel ( engine );
        if ( !relative.isValidUtf16 () || !validPath ( relative ) )
            throw Error{ "文件名不适合跨平台压缩。", relative };
        if ( !item.directory && options.excludes ( relative ) )
            return true;
        if ( item.size > quint64 ( std::numeric_limits<qint64>::max () ) )
            return false;
        const auto key = caseKey ( relative );
        if ( names.contains ( key ) )
            throw Error{ "要打包的项目重名，请先改名。", relative };
        names.insert ( key );
        item.rel = relative;
        if ( item.directory )
            pending.push_back ( items.size () );
        items.push_back ( std::move ( item ) );
        return true;
    };

    for ( const auto& path : inputs )
    {
        SevenItem item;
        item.path = path;
#ifdef Q_OS_WIN
        WIN32_FILE_ATTRIBUTE_DATA info{};
        const auto                wpath = nativePath ( path );
        if ( !GetFileAttributesExW ( reinterpret_cast<LPCWSTR> ( wpath.utf16 () ), GetFileExInfoStandard, &info ) )
            throw Error{ "无法读取源文件属性。", path };
        fillWinItem ( item, info );
#else
        fillPosixItem ( item );
#endif
        if ( !append ( std::move ( item ), QFileInfo ( path ).fileName () ) )
            return false;
    }

    while ( !pending.empty () )
    {
        const size_t idx = pending.back ();
        pending.pop_back ();
        const QString base   = items[ idx ].path + '/';
        const QString prefix = items[ idx ].rel + '/';
#ifdef Q_OS_WIN
        const auto       pattern = nativePath ( base + '*' );
        WIN32_FIND_DATAW record{};
        HANDLE           h = FindFirstFileExW (
            reinterpret_cast<LPCWSTR> ( pattern.utf16 () ),
            FindExInfoBasic,
            &record,
            FindExSearchNameMatch,
            nullptr,
            FIND_FIRST_EX_LARGE_FETCH
        );
        if ( h == INVALID_HANDLE_VALUE && GetLastError () == ERROR_INVALID_PARAMETER )
            h = FindFirstFileW ( reinterpret_cast<LPCWSTR> ( pattern.utf16 () ), &record );
        if ( h == INVALID_HANDLE_VALUE )
        {
            if ( GetLastError () == ERROR_FILE_NOT_FOUND )
                continue;
            throw Error{ "无法读取源目录。", base };
        }
        const auto cleanup = qScopeGuard (
            [ h ]
            {
                FindClose ( h );
            }
        );
        do
        {
            const auto name = QString::fromWCharArray ( record.cFileName );
            if ( name == "." || name == ".." )
                continue;
            SevenItem child;
            child.path = base + name;
            fillWinItem ( child, record );
            if ( !append ( std::move ( child ), prefix + name ) )
                return false;
        }
        while ( FindNextFileW ( h, &record ) );
        if ( GetLastError () != ERROR_NO_MORE_FILES )
            throw Error{ "未完整读取源目录。", base };
#else
        const int fd = ::open (
            QFile::encodeName ( items[ idx ].path ).constData (),
            O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC
        );
        if ( fd < 0 )
            throw Error{ "无法读取源目录。", base };
        DIR* dir = fdopendir ( fd );
        if ( !dir )
        {
            ::close ( fd );
            throw Error{ "无法读取源目录。", base };
        }
        const auto cleanup = qScopeGuard (
            [ dir ]
            {
                closedir ( dir );
            }
        );
        for ( ;; )
        {
            errno      = 0;
            auto* dent = readdir ( dir );
            if ( !dent )
            {
                if ( errno )
                    throw Error{ "未完整读取源目录。", base };
                break;
            }
            const auto name = decodeUtf8 ( static_cast<const char*> ( dent->d_name ) );
            if ( name == "." || name == ".." )
                continue;
            if ( QFile::encodeName ( name ) != dent->d_name )
                throw Error{ "源文件名无法无损转换为 UTF-8。", base };
            SevenItem child;
            child.path = base + name;
            fillPosixItem ( child );
            if ( !append ( std::move ( child ), prefix + name ) )
                return false;
        }
#endif
    }
    return !items.empty ();
}

// Identify likely incompressible extents of an independent LZMA2 block.
// Ignore a short final page and keep normal coding for any repeated anchor.
// A false positive changes only the choice of standard LZMA2 COPY vs LZMA.
void planStoredPages ( const Byte* data, size_t size, Byte* pages, size_t pageSize ) noexcept
{
    const auto count = size / pageSize;
    std::fill_n ( pages, count, Byte{} );
    const size_t               bucketCount = std::bit_ceil ( std::clamp<size_t> ( size / 64, 16384, 1 << 20 ) );
    std::unique_ptr<quint32[]> seen ( new ( std::nothrow ) quint32[ bucketCount ]{} );
    if ( !seen )
        return;
    for ( size_t i = 0; i < count; ++i )
    {
        const auto* p = data + i * pageSize;
        if ( !flatHistogram ( p, pageSize ) )
            continue;
        bool repeated = false;
        for ( size_t j = 0; j + 8 <= pageSize; ++j )
        {
            if ( ( j & 255 ) && ( qFromLittleEndian<quint32> ( p + j ) * 2654435761u >> 25 ) != 1 )
                continue;
            const auto key         = qFromLittleEndian<quint64> ( p + j ) * 0x9e3779b97f4a7c15ULL;
            auto&      entry       = seen[ ( key >> 32 ) & ( bucketCount - 1 ) ];
            const auto fingerprint = quint32 ( key ) | 1u;
            repeated |= entry == fingerprint;
            entry = fingerprint;
        }
        pages[ i ] = !repeated;
    }
}

struct SevenMethodSpec
{
    bool    store      = false;
    bool    hasDict    = false;
    bool    hasBlock   = false;
    bool    hasFb      = false;
    bool    hasLc      = false;
    bool    hasLp      = false;
    bool    hasPb      = false;
    bool    hasMc      = false;
    bool    bt3        = false;
    bool    hasAlgo    = false;
    bool    hasMt      = false;
    quint64 dictBytes  = 0;
    quint64 blockBytes = 0;
    int     fb         = 32;
    int     lc         = 3;
    int     lp         = 0;
    int     pb         = 2;
    quint32 mc         = 32;
    int     algo       = 1;
    int     mt         = 0;
};

// The largest automatic 7z profile has distinct BT4 and output queues.
// Keep headroom for the OS and for other processes, including their commit.
int fitStructuredWorkers ( SevenMethodSpec& spec, const Engine& engine, int maxWideWorkers, bool standard )
{
    const size_t cap = maxDictionaryBytes ( engine );
    size_t room = 2048 * MiB;
#ifdef Q_OS_WIN
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof ( status );
    if ( GlobalMemoryStatusEx ( &status ) )
    {
        const auto physical = maxWideWorkers || standard ? status.ullAvailPhys * 2 / 3 : status.ullAvailPhys / 2;
        room = size_t ( std::min<quint64> ( { physical, status.ullAvailPageFile * 3 / 4,
                                               std::numeric_limits<size_t>::max () } ) );
    }
#else
    if ( const size_t available = availablePhysicalBytes () )
        room = available / 2;
#endif
    const size_t budget = std::min ( std::max ( cap, 4096 * MiB ), room );
    // The 256 MiB blocks keep at least a quarter-block history. Smaller
    // dictionaries can save a worker without going back to 128 MiB blocks.
    if ( maxWideWorkers && spec.blockBytes == 128 * MiB )
    {
        constexpr size_t block = 256 * MiB;
        constexpr size_t output = block + 2 * MiB;
        const auto plan = wideLzmaPlan ( maxWideWorkers, budget, cap, block + 16 * MiB + output, output + 4 * MiB );
        if ( plan.workers )
        {
            spec.blockBytes = block;
            spec.dictBytes  = plan.dictionary;
            spec.fb         = plan.fastBytes;
            spec.mc         = plan.cycles;
            return plan.workers;
        }
    }
    if ( standard && spec.blockBytes == 64 * MiB && cap >= 1153 * MiB && budget >= 8192 * MiB )
    {
        constexpr size_t block = 128 * MiB, dict = 64 * MiB;
        // The normal-level pipeline queues two outputs for each worker.
        constexpr size_t worker = block + 8 * dict + std::bit_ceil ( dict ) + 16 * MiB + 2 * ( block + MiB );
        spec.blockBytes = block;
        spec.dictBytes  = dict;
        spec.fb         = 96;
        spec.mc         = 6;
        return int ( std::min<size_t> ( 12, ( budget - 4 * MiB ) / worker ) );
    }
    if ( spec.blockBytes == 64 * MiB )
    {
        if ( budget < 4096 * MiB )
            spec.dictBytes = 24 * MiB;
        else if ( budget < 8192 * MiB )
            spec.dictBytes = 32 * MiB;
    }
    // One input and at most two outputs per worker. BT4 uses two 32-bit
    // links per dictionary position plus a power-of-two hash table.
    const size_t dict = size_t ( spec.dictBytes );
    const size_t perBlock = 32 * MiB + 8 * dict + std::bit_ceil ( dict ) + 3 * spec.blockBytes;
    return int ( std::clamp<size_t> ( budget / perBlock, 1, 12 ) );
}

bool parseSizeToken ( QStringView text, quint64& out )
{
    if ( text.isEmpty () )
        return false;
    int         shift  = 0;
    QChar       last   = text.back ().toLower ();
    QStringView digits = text;
    if ( last == 'b' )
        digits.chop ( 1 );
    else if ( last == 'k' )
    {
        shift = 10;
        digits.chop ( 1 );
    }
    else if ( last == 'm' )
    {
        shift = 20;
        digits.chop ( 1 );
    }
    else if ( last == 'g' )
    {
        shift = 30;
        digits.chop ( 1 );
    }
    bool          ok = false;
    const quint64 v  = digits.toULongLong ( &ok );
    if ( !ok || v == 0 )
        return false;
    if ( shift && v > ( std::numeric_limits<quint64>::max () >> shift ) )
        return false;
    out = v << shift;
    return true;
}

bool parseSevenMethod ( const QString& method, int level, SevenMethodSpec& spec )
{
    spec = {};
    if ( level == 0 || method.compare ( "Copy", Qt::CaseInsensitive ) == 0
         || method.compare ( "Store", Qt::CaseInsensitive ) == 0 )
    {
        spec.store = true;
        return true;
    }
    if ( method.isEmpty () || method.compare ( "LZMA2", Qt::CaseInsensitive ) == 0 )
        return true;
    if ( !method.startsWith ( "LZMA2:", Qt::CaseInsensitive ) )
        return false;
    const auto parts = method.mid ( 6 ).split ( ':', Qt::SkipEmptyParts );
    for ( const auto& part : parts )
    {
        const auto eq = part.indexOf ( '=' );
        if ( eq <= 0 )
            return false;
        const auto key = part.left ( eq ).toLower ();
        const auto val = QStringView ( part ).sliced ( eq + 1 );
        if ( key == "d" )
        {
            if ( !parseSizeToken ( val, spec.dictBytes ) )
                return false;
            spec.hasDict = true;
        }
        else if ( key == "c" )
        {
            if ( val.compare ( u"on", Qt::CaseInsensitive ) == 0 )
                spec.blockBytes = 0;
            else if ( !parseSizeToken ( val, spec.blockBytes ) )
                return false;
            spec.hasBlock = true;
        }
        else if ( key == "fb" )
        {
            bool ok = false;
            spec.fb = val.toInt ( &ok );
            if ( !ok || spec.fb < 5 || spec.fb > 273 )
                return false;
            spec.hasFb = true;
        }
        else if ( key == "lc" )
        {
            bool ok = false;
            spec.lc = val.toInt ( &ok );
            if ( !ok || spec.lc < 0 || spec.lc > 8 )
                return false;
            spec.hasLc = true;
        }
        else if ( key == "lp" )
        {
            bool ok = false;
            spec.lp = val.toInt ( &ok );
            if ( !ok || spec.lp < 0 || spec.lp > 4 )
                return false;
            spec.hasLp = true;
        }
        else if ( key == "pb" )
        {
            bool ok = false;
            spec.pb = val.toInt ( &ok );
            if ( !ok || spec.pb < 0 || spec.pb > 4 )
                return false;
            spec.hasPb = true;
        }
        else if ( key == "mf" && val.compare ( u"bt3", Qt::CaseInsensitive ) == 0 )
            spec.bt3 = true;
        else if ( key == "mc" )
        {
            bool ok = false;
            spec.mc = val.toUInt ( &ok );
            if ( !ok || spec.mc < 1 )
                return false;
            spec.hasMc = true;
        }
        else if ( key == "a" )
        {
            bool ok   = false;
            spec.algo = val.toInt ( &ok );
            if ( !ok || ( spec.algo != 0 && spec.algo != 1 ) )
                return false;
            spec.hasAlgo = true;
        }
        else if ( key == "mt" )
        {
            bool ok = false;
            spec.mt = val.toInt ( &ok );
            if ( !ok || spec.mt < 1 || spec.mt > 64 )
                return false;
            spec.hasMt = true;
        }
        else
            return false;
    }
    return true;
}

quint64 defaultDictForLevel ( int level )
{
    if ( level <= 1 )
        return 64 * 1024;
    if ( level <= 3 )
        return 1 * MiB;
    if ( level <= 5 )
        return 16 * MiB;
    if ( level <= 7 )
        return 32 * MiB;
    return 64 * MiB;
}

quint64 roundUpDict ( quint64 bytes )
{
    constexpr quint64 minDict = 4096;
    constexpr quint64 maxDict = quint64 ( 1 ) << 30;
    if ( bytes <= minDict )
        return minDict;
    if ( bytes >= maxDict )
        return maxDict;
    return std::bit_ceil ( bytes );
}

void writeVarInt ( QByteArray& out, quint64 v )
{
    unsigned char first = 0;
    unsigned char mask  = 0x80;
    unsigned char buf[ 9 ];
    int           i = 1;
    for ( ; i <= 8; ++i )
    {
        if ( v < ( quint64 ( 1 ) << ( 7 * i ) ) )
        {
            if ( i < 8 )
                first = static_cast<unsigned char> ( first | ( v >> ( 8 * ( i - 1 ) ) ) );
            break;
        }
        first = static_cast<unsigned char> ( first | mask );
        mask >>= 1;
    }
    if ( i > 8 )
    {
        buf[ 0 ] = 0xFF;
        for ( int j = 0; j < 8; ++j )
            buf[ 1 + j ] = static_cast<unsigned char> ( ( v >> ( 8 * j ) ) & 0xFF );
        out.append ( reinterpret_cast<const char*> ( buf ), 9 );
        return;
    }
    buf[ 0 ] = first;
    for ( int j = 0; j < i - 1; ++j )
        buf[ 1 + j ] = static_cast<unsigned char> ( ( v >> ( 8 * j ) ) & 0xFF );
    out.append ( reinterpret_cast<const char*> ( buf ), i );
}

void writeU32LE ( QByteArray& out, quint32 v )
{
    const quint32 le = qToLittleEndian ( v );
    out.append ( reinterpret_cast<const char*> ( &le ), 4 );
}

void writeU64LE ( QByteArray& out, quint64 v )
{
    const quint64 le = qToLittleEndian ( v );
    out.append ( reinterpret_cast<const char*> ( &le ), 8 );
}

void writeBitVector ( QByteArray& out, const std::vector<bool>& bits )
{
    unsigned char b    = 0;
    unsigned char mask = 0x80;
    for ( bool v : bits )
    {
        if ( v )
            b |= mask;
        mask >>= 1;
        if ( !mask )
        {
            out.append ( char ( b ) );
            b    = 0;
            mask = 0x80;
        }
    }
    if ( mask != 0x80 )
        out.append ( char ( b ) );
}

struct SevenFolder
{
    std::vector<size_t> itemIndices;
    quint64             packSize   = 0;
    quint64             unpackSize = 0;
    bool                store      = false;
    Byte                lzma2Prop  = 0;
};

class BufferedOut
{
    QFile&        file;
    QByteArray    buffer;
    const Engine& engine;
    quint64       written = 0;

public:
    BufferedOut ( QFile& f, const Engine& e, size_t capacity = 4 * MiB )
        : file ( f )
        , engine ( e )
    {
        buffer.reserve ( qsizetype ( capacity ) );
    }
    quint64 totalWritten () const
    {
        return written;
    }
    void write ( const void* data, size_t n )
    {
        if ( !n )
            return;
        checkCancel ( engine );
        const auto* src = static_cast<const char*> ( data );
        const auto  cap = size_t ( buffer.capacity () );
        if ( size_t ( buffer.size () ) + n <= cap )
        {
            buffer.append ( src, qsizetype ( n ) );
            written += n;
            return;
        }
        flush ();
        if ( n >= cap )
        {
            if ( file.write ( src, qint64 ( n ) ) != qint64 ( n ) )
                throw Error{ "写入 7Z 文件失败。", file.errorString () };
            written += n;
            return;
        }
        buffer.append ( src, qsizetype ( n ) );
        written += n;
    }
    void flush ()
    {
        if ( buffer.isEmpty () )
            return;
        if ( file.write ( buffer.constData (), buffer.size () ) != buffer.size () )
            throw Error{ "写入 7Z 文件失败。", file.errorString () };
        buffer.resize ( 0 );
    }
};

class SourceReader
{
    const SevenItem* item = nullptr;
    bool             sharedSources;
#ifdef Q_OS_WIN
    HANDLE handle = INVALID_HANDLE_VALUE;
    bool   shared = false;
#else
    int fd = -1;
#endif
public:
    explicit SourceReader ( bool sharedOk )
        : sharedSources ( sharedOk )
    {
    }
    ~SourceReader ()
    {
        // Explicit close verifies the snapshot. Never retry a failed check on unwind.
        close ( false );
    }
    void close ( bool verify = true )
    {
#ifdef Q_OS_WIN
        if ( handle != INVALID_HANDLE_VALUE )
        {
            if ( verify && shared && item )
                verifyWin ();
            CloseHandle ( handle );
            handle = INVALID_HANDLE_VALUE;
        }
#else
        if ( fd >= 0 )
        {
            if ( verify && item )
                verifyPosix ();
            ::close ( fd );
            fd = -1;
        }
#endif
        item = nullptr;
    }
    void open ( const SevenItem& m )
    {
        close ();
        item = &m;
#ifdef Q_OS_WIN
        const auto wpath   = nativePath ( m.path );
        auto       tryOpen = [ &wpath ] ( DWORD share )
        {
            return CreateFileW (
                reinterpret_cast<LPCWSTR> ( wpath.utf16 () ),
                GENERIC_READ,
                share,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
                nullptr
            );
        };
        shared = false;
        handle = tryOpen ( FILE_SHARE_READ );
        if ( handle == INVALID_HANDLE_VALUE && sharedSources && GetLastError () == ERROR_SHARING_VIOLATION )
        {
            handle = tryOpen ( FILE_SHARE_READ | FILE_SHARE_WRITE );
            shared = true;
        }
        if ( handle == INVALID_HANDLE_VALUE )
            throw Error{ "无法读取源文件。", m.path };
        verifyWin ();
#else
        Q_UNUSED ( sharedSources )
        fd = ::open ( QFile::encodeName ( m.path ).constData (), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK );
        if ( fd < 0 )
            throw Error{ "无法读取源文件。", m.path };
        verifyPosix ();
#endif
    }
    size_t read ( void* dst, size_t n )
    {
        if ( !n )
            return 0;
#ifdef Q_OS_WIN
        DWORD got = 0;
        if ( !ReadFile ( handle, dst, DWORD ( std::min<size_t> ( n, 0x40000000u ) ), &got, nullptr ) )
            throw Error{ "无法读取源文件。", item ? item->path : QString{} };
        return size_t ( got );
#else
        for ( ;; )
        {
            const auto r = ::read ( fd, dst, n );
            if ( r < 0 && errno == EINTR )
                continue;
            if ( r < 0 )
                throw Error{ "无法读取源文件。", item ? item->path : QString{} };
            return size_t ( r );
        }
#endif
    }

private:
#ifdef Q_OS_WIN
    void verifyWin () const
    {
        BY_HANDLE_FILE_INFORMATION info{};
        if ( !GetFileInformationByHandle ( handle, &info )
             || ( info.dwFileAttributes
                  & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_DIRECTORY ) )
             || ( ( quint64 ( info.nFileSizeHigh ) << 32 ) | info.nFileSizeLow ) != item->size
             || filetimeTicks ( info.ftLastWriteTime ) != item->mtime )
            throw Error{ "源文件已更改，已停止压缩。", item->path };
    }
#else
    void verifyPosix () const
    {
        struct stat st{};
        if ( fstat ( fd, &st ) || !S_ISREG ( st.st_mode ) || quint64 ( st.st_size ) != item->size
             || st.st_dev != item->device || st.st_ino != item->inode || st.st_ctim.tv_sec != item->changed.tv_sec
             || st.st_ctim.tv_nsec != item->changed.tv_nsec || timespecTicks ( st.st_mtim ) != item->mtime )
            throw Error{ "源文件已更改，已停止压缩。", item->path };
    }
#endif
};

struct FolderFeedStream : ISeqInStream
{
    std::vector<SevenItem>&    items;
    const std::vector<size_t>& indices;
    const Engine&              engine;
    SourceReader               reader;
    size_t                     pos      = 0;
    quint64                    left     = 0;
    quint32                    fileCrc  = 0;
    quint64                    done     = 0;
    quint64                    grand    = 0;
    int                        lastPct  = -1;
    std::exception_ptr         error;

    FolderFeedStream (
        std::vector<SevenItem>&    all,
        const std::vector<size_t>& folderItems,
        const Engine&              e,
        quint64                    alreadyDone,
        quint64                    totalBytes
    )
        : items ( all )
        , indices ( folderItems )
        , engine ( e )
        , reader ( e.sharedSources )
        , done ( alreadyDone )
        , grand ( std::max<quint64> ( 1, totalBytes ) )
    {
        Read = &FolderFeedStream::readThunk;
    }

    void report ( quint64 processed )
    {
        if ( !engine.progress )
            return;
        const int pct = std::min ( 99, int ( 100.0 * double ( processed ) / double ( grand ) ) );
        if ( pct > lastPct )
            engine.progress ( lastPct = pct, "正在压缩 7Z" );
    }

    std::unique_ptr<Byte[]> prefetch ( quint64 bytes, int threads )
    {
        if ( threads < 2 || engine.memoryMiB < 128 || indices.size () < 256
             || bytes > std::min<quint64> ( 64 * MiB, quint64 ( engine.memoryMiB ) * MiB / 4 )
             || bytes > indices.size () * quint64 ( 64 * 1024 )
             || std::any_of ( indices.begin (), indices.end (), [ & ] ( size_t i ) { return items[ i ].size > 2 * MiB; } ) )
            return {};
        std::unique_ptr<Byte[]> data ( new ( std::nothrow ) Byte[ size_t ( bytes ) ] );
        if ( !data )
            return {};

        // Split by file count: opening many small files dominates the cost.
        // Each reader fills a disjoint range in the original solid order.
        const int readers = std::min ( 4, threads );
        std::atomic_bool stop{ false };
        std::atomic<size_t> loaded{ 0 };
        QThreadPool pool;
        pool.setMaxThreadCount ( readers );
        auto drain = qScopeGuard ( [ & ] { stop = true; pool.waitForDone (); } );
        size_t offset = 0;
        for ( int i = 0; i < readers; ++i )
        {
            const size_t begin = indices.size () * i / readers;
            const size_t end = indices.size () * ( i + 1 ) / readers;
            auto* const dest = data.get () + offset;
            for ( size_t j = begin; j < end; ++j )
                offset += size_t ( items[ indices[ j ] ].size );
            pool.start ( [ &, begin, end, dest ]
            {
                try
                {
                    const WorkerPreference preference;
                    SourceReader source ( engine.sharedSources );
                    auto* p = dest;
                    for ( size_t j = begin; j < end && !stop; ++j )
                    {
                        auto& item = items[ indices[ j ] ];
                        source.open ( item );
                        const size_t length = size_t ( item.size );
                        for ( size_t n = 0; n < length; )
                        {
                            const size_t got = source.read ( p + n, length - n );
                            if ( !got )
                                throw Error{ "源文件长度变化，已停止压缩。", item.path };
                            n += got;
                        }
                        source.close ();
                        item.crc = libdeflate_crc32 ( 0, p, length );
                        p += length;
                        loaded.fetch_add ( length, std::memory_order_relaxed );
                    }
                }
                catch ( ... )
                {
                    if ( !stop.exchange ( true ) )
                        error = std::current_exception ();
                }
            } );
        }
        // Only the coordinator calls the UI. Reserve half the group for encoding.
        while ( !pool.waitForDone ( 20 ) )
        {
            checkCancel ( engine );
            report ( done + loaded.load ( std::memory_order_relaxed ) / 2 );
        }
        drain.dismiss ();
        if ( error )
            std::rethrow_exception ( error );
        if ( loaded != bytes )
            throw Error{ "读取源文件失败。" };
        report ( done + bytes / 2 );
        checkCancel ( engine );
        return data;
    }

    static SRes readThunk ( ISeqInStreamPtr p, void* buf, size_t* size )
    {
        auto* self = const_cast<FolderFeedStream*> ( static_cast<const FolderFeedStream*> ( p ) );
        try
        {
            const size_t wanted = *size;
            *size               = 0;
            if ( !wanted )
                return SZ_OK;
            size_t filled = 0;
            while ( filled < wanted )
            {
                checkCancel ( self->engine );
                if ( !self->left )
                {
                    if ( self->pos > 0 && self->pos <= self->indices.size () )
                    {
                        auto& prev = self->items[ self->indices[ self->pos - 1 ] ];
                        prev.crc   = self->fileCrc;
                        self->fileCrc = 0;
                        self->reader.close ();
                    }
                    if ( self->pos >= self->indices.size () )
                    {
                        ++self->pos;
                        break;
                    }
                    auto& next = self->items[ self->indices[ self->pos++ ] ];
                    self->reader.open ( next );
                    self->left    = next.size;
                    self->fileCrc = 0;
                }
                const size_t ask = size_t ( std::min<quint64> ( wanted - filled, self->left ) );
                const size_t got = self->reader.read ( static_cast<char*> ( buf ) + filled, ask );
                if ( !got )
                    throw Error{ "源文件长度变化，已停止压缩。", self->items[ self->indices[ self->pos - 1 ] ].path };
                self->fileCrc = libdeflate_crc32 ( self->fileCrc, static_cast<char*> ( buf ) + filled, got );
                self->left -= got;
                filled += got;
                self->done += got;
            }
            // Finalize last file if its last byte was just consumed.
            if ( !self->left && self->pos == self->indices.size () )
            {
                auto& prev = self->items[ self->indices[ self->pos - 1 ] ];
                prev.crc   = self->fileCrc;
                self->fileCrc = 0;
                self->reader.close ();
                ++self->pos;
            }
            *size = filled;
            self->report ( self->done );
            return SZ_OK;
        }
        catch ( ... )
        {
            self->error = std::current_exception ();
            *size       = 0;
            return SZ_ERROR_READ;
        }
    }
};

struct OutStreamSink : ISeqOutStream
{
    BufferedOut&       out;
    quint64            written = 0;
    std::exception_ptr error;
    explicit OutStreamSink ( BufferedOut& o )
        : out ( o )
    {
        Write = &OutStreamSink::writeThunk;
    }
    static size_t writeThunk ( ISeqOutStreamPtr p, const void* data, size_t size )
    {
        auto* self = const_cast<OutStreamSink*> ( static_cast<const OutStreamSink*> ( p ) );
        try
        {
            self->out.write ( data, size );
            self->written += size;
            return size;
        }
        catch ( ... )
        {
            self->error = std::current_exception ();
            return 0;
        }
    }
};

struct MemOutSink : ISeqOutStream
{
    QByteArray& data;
    explicit MemOutSink ( QByteArray& d )
        : data ( d )
    {
        Write = &MemOutSink::writeThunk;
    }
    static size_t writeThunk ( ISeqOutStreamPtr p, const void* buf, size_t size )
    {
        auto* self = const_cast<MemOutSink*> ( static_cast<const MemOutSink*> ( p ) );
        self->data.append ( static_cast<const char*> ( buf ), qsizetype ( size ) );
        return size;
    }
};

struct CancelProgress : ICompressProgress
{
    const Engine& engine;
    explicit CancelProgress ( const Engine& e )
        : engine ( e )
    {
        Progress = &CancelProgress::thunk;
    }
    static SRes thunk ( ICompressProgressPtr p, UInt64, UInt64 )
    {
        auto* self = static_cast<const CancelProgress*> ( p );
        return ( self->engine.cancelled && self->engine.cancelled () ) ? SZ_ERROR_PROGRESS : SZ_OK;
    }
};

void buildRawHeader (
    QByteArray&                     hdr,
    const std::vector<SevenFolder>& folders,
    const std::vector<SevenItem>&   orderedItems,
    size_t                          numNonEmpty,
    size_t                          numEmptyStreams,
    bool                            namesLast
)
{
    hdr.clear ();
    hdr.append ( char ( 0x01 ) ); // kHeader

    if ( !folders.empty () )
    {
        hdr.append ( char ( 0x04 ) ); // kMainStreamsInfo

        // PackInfo
        hdr.append ( char ( 0x06 ) ); // kPackInfo
        writeVarInt ( hdr, 0 );       // PackPos (relative to byte 32)
        writeVarInt ( hdr, folders.size () );
        hdr.append ( char ( 0x09 ) ); // kSize
        for ( const auto& f : folders )
            writeVarInt ( hdr, f.packSize );
        hdr.append ( char ( 0x00 ) ); // kEnd (PackInfo)

        // UnPackInfo
        hdr.append ( char ( 0x07 ) ); // kUnPackInfo
        hdr.append ( char ( 0x0B ) ); // kFolder
        writeVarInt ( hdr, folders.size () );
        hdr.append ( char ( 0x00 ) ); // External = 0
        for ( const auto& f : folders )
        {
            writeVarInt ( hdr, 1 ); // NumCoders = 1
            if ( f.store )
            {
                hdr.append ( char ( 0x01 ) ); // CodecIdSize=1, no props
                hdr.append ( char ( 0x00 ) ); // Copy coder ID
            }
            else
            {
                hdr.append ( char ( 0x21 ) ); // CodecIdSize=1, has attributes (0x20)
                hdr.append ( char ( 0x21 ) ); // LZMA2 coder ID
                writeVarInt ( hdr, 1 );       // PropsSize = 1
                hdr.append ( char ( f.lzma2Prop ) );
            }
        }
        hdr.append ( char ( 0x0C ) ); // kCodersUnPackSize
        for ( const auto& f : folders )
            writeVarInt ( hdr, f.unpackSize );
        hdr.append ( char ( 0x00 ) ); // kEnd (UnPackInfo)

        // SubStreamsInfo: omit FolderCRCs in UnPackInfo and store every stream CRC
        // here so both 7zArcIn.c and 7z.dll populate per-file kpidCRC even for 1-file folders.
        bool anyMulti = false;
        for ( const auto& f : folders )
            anyMulti |= f.itemIndices.size () > 1;
        hdr.append ( char ( 0x08 ) ); // kSubStreamsInfo
        if ( anyMulti )
        {
            hdr.append ( char ( 0x0D ) ); // kNumUnPackStream
            for ( const auto& f : folders )
                writeVarInt ( hdr, f.itemIndices.size () );
            hdr.append ( char ( 0x09 ) ); // kSize
            for ( const auto& f : folders )
            {
                for ( size_t k = 0; k + 1 < f.itemIndices.size (); ++k )
                    writeVarInt ( hdr, orderedItems[ f.itemIndices[ k ] ].size );
            }
        }
        hdr.append ( char ( 0x0A ) ); // kCRC (all non-empty streams)
        hdr.append ( char ( 0x01 ) ); // AllAreDefined = 1
        for ( const auto& f : folders )
        {
            for ( size_t idx : f.itemIndices )
                writeU32LE ( hdr, orderedItems[ idx ].crc );
        }
        hdr.append ( char ( 0x00 ) ); // kEnd (SubStreamsInfo)

        hdr.append ( char ( 0x00 ) ); // kEnd (MainStreamsInfo)
    }

    // FilesInfo
    hdr.append ( char ( 0x05 ) ); // kFilesInfo
    writeVarInt ( hdr, orderedItems.size () );

    if ( numEmptyStreams > 0 )
    {
        std::vector<bool> emptyBits ( orderedItems.size (), false );
        std::vector<bool> emptyFileBits;
        emptyFileBits.reserve ( numEmptyStreams );
        for ( size_t i = numNonEmpty; i < orderedItems.size (); ++i )
        {
            emptyBits[ i ] = true;
            emptyFileBits.push_back ( !orderedItems[ i ].directory );
        }
        QByteArray esData;
        writeBitVector ( esData, emptyBits );
        hdr.append ( char ( 0x0E ) ); // kEmptyStream
        writeVarInt ( hdr, esData.size () );
        hdr.append ( esData );

        bool anyEmptyFile = false;
        for ( bool b : emptyFileBits )
            anyEmptyFile |= b;
        if ( anyEmptyFile )
        {
            QByteArray efData;
            writeBitVector ( efData, emptyFileBits );
            hdr.append ( char ( 0x0F ) ); // kEmptyFile
            writeVarInt ( hdr, efData.size () );
            hdr.append ( efData );
        }
    }

    // kName (UTF-16LE, null-terminated, forward slashes)
    const auto appendNames = [ & ]
    {
        QByteArray names;
        names.append ( char ( 0x00 ) ); // External = 0
        for ( const auto& item : orderedItems )
        {
            const auto* u16 = item.rel.utf16 ();
            names.append ( reinterpret_cast<const char*> ( u16 ), qsizetype ( item.rel.size () ) * 2 );
            names.append ( '\0' );
            names.append ( '\0' );
        }
        hdr.append ( char ( 0x11 ) ); // kName
        writeVarInt ( hdr, names.size () );
        hdr.append ( names );
    };
    if ( !namesLast )
        appendNames ();

    // kMTime
    {
        QByteArray mtimes;
        mtimes.reserve ( 2 + qsizetype ( orderedItems.size () ) * 8 );
        mtimes.append ( char ( 0x01 ) ); // AllAreDefined = 1
        mtimes.append ( char ( 0x00 ) ); // External = 0
        for ( const auto& item : orderedItems )
            writeU64LE ( mtimes, item.mtime );
        hdr.append ( char ( 0x14 ) ); // kMTime
        writeVarInt ( hdr, mtimes.size () );
        hdr.append ( mtimes );
    }

    // kWinAttributes
    {
        QByteArray attrs;
        attrs.reserve ( 2 + qsizetype ( orderedItems.size () ) * 4 );
        attrs.append ( char ( 0x01 ) ); // AllAreDefined = 1
        attrs.append ( char ( 0x00 ) ); // External = 0
        for ( const auto& item : orderedItems )
            writeU32LE ( attrs, item.attributes );
        hdr.append ( char ( 0x15 ) ); // kWinAttributes
        writeVarInt ( hdr, attrs.size () );
        hdr.append ( attrs );
    }

    if ( namesLast )
        appendNames ();
    hdr.append ( char ( 0x00 ) ); // kEnd (FilesInfo)
    hdr.append ( char ( 0x00 ) ); // kEnd (Header)
}
#endif // ASTRA_NATIVE_7Z_ENC
} // namespace

#ifndef ASTRA_SYSTEM_LZMA2
int decodeSevenBlocks (
    const Archive&      a,
    const Engine&       engine,
    const SevenWrite&   write,
    const SevenWriteAt& writeAt,
    const SevenStage&   prepare
)
{
    if ( !a.nativeSeven || a.format != "7z" || a.encrypted || engine.forceExternal || a.unpacked < 8 * qint64 ( MiB )
         || a.size <= 32 || quint64 ( a.size ) > PTRDIFF_MAX || quint64 ( a.unpacked ) > PTRDIFF_MAX
         || engine.memoryMiB < 16 || engine.threads == 1 || !a.method.startsWith ( "LZMA2" ) )
        return 0;
    // Finish a short run in one wave when every block fits in the budget.
    // Leave room in the queue for sequential writes during longer runs.
    const int automatic = a.unpacked <= engine.memoryMiB * qint64 ( MiB ) ? 24 : 16;
    const int limit =
        std::min ( QThread::idealThreadCount (), engine.threads > 0 ? std::min ( engine.threads, 32 ) : automatic );
    if ( limit < 2 )
        return 0;
    QFile file ( a.source () );
    if ( !file.open ( QIODevice::ReadOnly ) || file.size () != a.size )
        return 0;
    const auto data = file.map ( 0, a.size );
    if ( !data )
        return 0;
    initializeCrcTables ();
    const size_t dictCap = maxDictionaryBytes ( engine );
    BoundedAlloc alloc ( dictCap, std::max ( dictCap, size_t ( engine.memoryMiB ) * MiB ) );
    Mapping      stream ( data, size_t ( a.size ) );
    Header       header ( &alloc );
    auto&        h = header.info;
    if ( SzArEx_Open ( &h, &stream, &alloc, &alloc ) != SZ_OK || h.db.NumFolders != 1 || h.db.NumPackStreams != 1
         || !h.NumFiles || h.NumFiles > a.entries.size ()
         || SzAr_GetFolderUnpackSize ( &h.db, 0 ) != UInt64 ( a.unpacked ) || h.dataPos > stream.size
         || h.db.PackPositions[ 0 ] != 0 || h.db.PackPositions[ 1 ] > stream.size - h.dataPos )
        return 0;
    const Byte* desc     = h.db.CodersData + h.db.FoCodersOffsets[ 0 ];
    const auto  descSize = h.db.FoCodersOffsets[ 1 ] - h.db.FoCodersOffsets[ 0 ];
    CSzData     coder{ desc, descSize };
    CSzFolder   folder{};
    if ( SzGetNextFolderItem ( &folder, &coder ) != SZ_OK || coder.Size || folder.NumCoders != 1
         || folder.NumPackStreams != 1 || folder.Coders[ 0 ].MethodID != 0x21 || folder.Coders[ 0 ].PropsSize != 1
         || folder.Coders[ 0 ].PropsOffset >= descSize )
        return 0;
    const Byte prop = desc[ folder.Coders[ 0 ].PropsOffset ];
    if ( prop > 40 )
        return 0;
    // Cross-check both views of the archive before creating a single output.
    for ( qsizetype i = 0; i < a.entries.size (); ++i )
    {
        const auto& e = a.entries.at ( i );
        if ( i >= h.NumFiles )
        {
            if ( !e.synthetic )
                return 0;
            continue;
        }
        if ( e.synthetic || e.link || e.encrypted || e.folder != bool ( SzArEx_IsDir ( &h, i ) )
             || SzArEx_GetFileSize ( &h, i ) != UInt64 ( e.folder ? 0 : e.size ) )
            return 0;
        if ( !e.folder && e.size
             && ( !SzBitWithVals_Check ( &h.CRCs, i ) || e.crc.isEmpty ()
                  || e.crc.toUInt ( nullptr, 16 ) != h.CRCs.Vals[ i ] ) )
            return 0;
    }
    // The writer can retain 16 two-MiB batches for small files.
    const int  reserve = write && a.files >= 16 && engine.memoryMiB >= 96 ? 32 : 0;
    const auto budget  = size_t ( engine.memoryMiB - reserve ) * MiB;
    // Match Lzma2Dec_GetOldProps. Retain all permitted distances.
    const size_t dict = prop == 40 ? UINT32_MAX : ( size_t ( 2 | ( prop & 1 ) ) << ( prop / 2 + 11 ) );
    if ( dict > dictCap )
        return 0;
    // If even two streaming dictionaries cannot fit, parsing can
    // stop as soon as an independent block cannot fit twice either.
    const auto limitBytes = budget / 2 - 65536;
    bool tryMap = false;
#if ( defined( __MINGW64__ ) && defined( __x86_64__ ) ) || defined( _MSC_VER )
    // A whole NTFS output span can hold the dictionary. If mapping is
    // unavailable, at least one private history still fits the RAM limit.
    tryMap = writeAt && prepare && engine.preallocate && engine.memoryMiB == 384
             && size_t ( a.unpacked ) > budget && dict <= 256 * MiB;
#endif
    const auto maxBlock = h.NumFiles == 1 && ( dict <= limitBytes || tryMap )
                        ? std::numeric_limits<size_t>::max () : limitBytes;
    std::vector<Block> blocks;
    size_t             copied = 0;
    if ( !plan (
             data + h.dataPos,
             size_t ( h.db.PackPositions[ 1 ] ),
             size_t ( a.unpacked ),
             blocks,
             engine,
             maxBlock,
             copied
         ) )
        return 0;
    size_t largest = 1;
    for ( const auto& b : blocks )
        largest = std::max ( largest, b.size );
    const int  count  = std::min ( { limit, int ( blocks.size () ), int ( budget / ( largest + 65536 ) ) } );
    const bool single = h.NumFiles == 1;
    if ( single && ( !write || writeAt ) && largest <= size_t ( std::numeric_limits<z_off_t>::max () )
         && !SzArEx_IsDir ( &h, 0 ) && SzBitWithVals_Check ( &h.CRCs, 0 ) && h.UnpackPositions[ 0 ] == 0
         && h.UnpackPositions[ 1 ] == UInt64 ( a.unpacked ) )
    {
        // Use at least one handoff interval for small dictionaries.
        size_t    window  = std::max ( 2 * MiB, dict );
        const int streams = std::min ( { limit, int ( blocks.size () ), int ( budget / ( window + 65536 ) ) } );
#if ( defined( __MINGW64__ ) && defined( __x86_64__ ) ) || defined( _MSC_VER )
        // The output, on a local preallocated NTFS staging file, can be its
        // own history. Avoid remapping almost the same dictionary every few
        // MiB. Bound file-backed views separately from private buffers, just
        // as in the single-member ZIP reader. Never raise a user-set limit.
        if ( tryMap && largest >= 16 * MiB )
        {
            const size_t available = availablePhysicalBytes ();
            const bool wide = window >= 64 * MiB && largest >= 96 * MiB;
            const auto mapped = wide ? std::min ( size_t ( 4098 ) * MiB, available / 4 )
                                     : std::min ( size_t ( 1536 ) * MiB, available / 8 );
            const int logical = QThread::idealThreadCount ();
            const int active = engine.threads > 0 ? limit : std::min ( logical, 24 );
            const auto desired = std::min ( largest, window + 16 * MiB );
            int writers = std::min ( { active, int ( blocks.size () ), int ( mapped / ( desired + 131072 ) ) } );
            // Whole views avoid repeatedly mapping the same history.
            const int whole = int ( mapped / ( largest + 131072 ) );
            if ( whole >= 2 && ( whole + 1 == writers || ( wide && whole < writers && whole * 4 >= writers * 3 ) ) )
                writers = whole;
            if ( writers >= 2 && writers > count && mapped > budget && writers >= streams )
            {
                // Preserve a full non-MiB-aligned block whenever it fits.
                // Round down only a partial view with spare room after the dictionary.
                const auto room = mapped / writers - 131072;
                const auto view = largest <= room ? largest : room / MiB * MiB;
                return streamSingle (
                    a, engine, h, blocks, prop, window, writers, &alloc, write, writeAt, prepare, view, streams
                );
            }
        }
#endif
        // A tight ring can stall every worker behind a single slow block.
        // When a whole reset span fits the dictionary, recycle each worker
        // as soon as its CRC is ready; the final CRC still follows file order.
        if ( streams >= 2 && streams == count && largest >= 16 * MiB && largest <= window
             && size_t ( streams ) < blocks.size () && budget / ( largest + 65536 ) == size_t ( streams ) )
        {
            size_t view = 0;
#if ( defined( __MINGW64__ ) && defined( __x86_64__ ) ) || defined( _MSC_VER )
            if ( prepare && writeAt && budget / streams >= largest + 131072 )
                view = largest;
#endif
            return streamSingle ( a, engine, h, blocks, prop, window, streams, &alloc, write, writeAt, prepare, view );
        }
        if ( streams >= 2 && streams > count )
        {
            // If full dictionaries would leave most cores idle across
            // several waves of range decoding, use the threaded handler.
            // Stored chunks benefit from the direct mapped writes instead.
            if ( writeAt && !engine.threads && dict >= 64 * MiB && streams * 2 < limit
                 && size_t ( streams ) < blocks.size () && copied < size_t ( a.unpacked ) / 2 )
                return 0;
#if ( defined( __MINGW64__ ) && defined( __x86_64__ ) ) || defined( _MSC_VER )
            if ( prepare && writeAt && budget >= 128 * MiB && largest >= 32 * MiB )
            {
                // Reserve 64 KiB each for alignment and model state. The
                // active views together stay inside the configured budget.
                const int writers = std::min ( streams, int ( budget / ( window + 4 * MiB + 131072 ) ) );
                if ( writers >= 2 && writers > count )
                {
                    const auto view = ( budget / writers - 131072 ) / MiB * MiB;
                    return streamSingle (
                        a,
                        engine,
                        h,
                        blocks,
                        prop,
                        window,
                        writers,
                        &alloc,
                        write,
                        writeAt,
                        prepare,
                        view
                    );
                }
            }
#endif
            if ( writeAt && size_t ( streams ) * ( 4 * MiB + 65536 ) <= budget )
                window = std::max ( window, 4 * MiB );
            return streamSingle ( a, engine, h, blocks, prop, window, streams, &alloc, write, writeAt, prepare, 0 );
        }
    }
    if ( count < 2 )
        return 0;

    // Recycle bounded buffers. The consumer commits bytes in input order,
    // so a file may cross blocks and a block may span thousands of files.
    // Spare slots let busy workers start the following wave while the
    // consumer is still writing earlier blocks to disk.
    const auto  capacity = std::min ( { size_t ( count * 2 ), blocks.size (), budget / ( largest + 65536 ) } );
    auto        ring     = std::make_unique<Slot[]> ( capacity );
    QThreadPool pool;
    pool.setMaxThreadCount ( count );
    auto launch = [ & ] ( size_t index )
    {
        auto& slot = ring[ index % capacity ];
        if ( !slot.data )
            slot.data = std::make_unique_for_overwrite<Byte[]> ( largest );
        pool.start (
            [ &, index ]
            {
                thread_local const WorkerPreference preference;
                auto&       out      = ring[ index % capacity ];
                const auto& b        = blocks[ index ];
                const bool  last     = index + 1 == blocks.size ();
                size_t      got      = b.size;
                size_t      consumed = b.packed;
                ELzmaStatus status{};
                const auto  rc = Lzma2Decode (
                    out.data.get (),
                    &got,
                    b.input,
                    &consumed,
                    prop,
                    last ? LZMA_FINISH_END : LZMA_FINISH_ANY,
                    &status,
                    &alloc
                );
                out.ok = rc == SZ_OK && got == b.size && consumed == b.packed
                      && status == ( last ? LZMA_STATUS_FINISHED_WITH_MARK : LZMA_STATUS_NOT_FINISHED );
                if ( out.ok && single )
                    out.crc = libdeflate_crc32 ( 0, out.data.get (), got );
                out.ready.release ();
            }
        );
    };
    for ( size_t i = 0; i < capacity; ++i )
        launch ( i );
    UInt32  fileIndex = 0;
    quint32 crc = 0, folderCrc = 0;
    size_t  position = 0;
    for ( size_t index = 0; index < blocks.size (); ++index )
    {
        auto& slot = ring[ index % capacity ];
        while ( !slot.ready.tryAcquire ( 1, 40 ) )
            checkCancel ( engine );
        if ( !slot.ok )
            throw Error{ "LZMA2 数据块损坏。", a.path };
        if ( single )
        {
            crc       = crc32_combine ( crc, slot.crc, z_off_t ( blocks[ index ].size ) );
            folderCrc = crc;
        }
        size_t offset = 0;
        while ( fileIndex < h.NumFiles )
        {
            checkCancel ( engine );
            const auto& e       = a.entries.at ( fileIndex );
            const auto  fileEnd = h.UnpackPositions[ fileIndex + 1 ];
            if ( offset == blocks[ index ].size && fileEnd > position )
                break;
            const auto n = std::min<size_t> (
                { size_t ( fileEnd - position ),
                    blocks[ index ].size - offset,
                    single ? blocks[ index ].size : 4 * MiB }
            );
            const Byte* src = slot.data.get () + offset;
            if ( n && !single )
            {
                const auto partial = libdeflate_crc32 ( 0, src, n );
                crc                = crc32_combine ( crc, partial, z_off_t ( n ) );
                if ( SzBitWithVals_Check ( &h.db.FolderCRCs, 0 ) )
                    folderCrc = crc32_combine ( folderCrc, partial, z_off_t ( n ) );
            }
            offset += n;
            position += n;
            const bool last = fileEnd == position;
            if ( last && SzBitWithVals_Check ( &h.CRCs, fileIndex ) && h.CRCs.Vals[ fileIndex ] != crc )
                throw Error{ "7Z 文件 CRC 校验失败。", e.path };
            if ( write )
                write ( int ( fileIndex ), reinterpret_cast<const char*> ( src ), n, last );
            if ( last )
            {
                crc = 0;
                ++fileIndex;
            }
        }
        if ( offset != blocks[ index ].size )
            throw Error{ "7Z 文件长度与目录不符。", a.path };
        if ( index + capacity < blocks.size () )
            launch ( index + capacity );
        if ( engine.progress )
            engine.progress ( int ( 100.0 * position / a.unpacked ), a.name () );
    }
    if ( position != size_t ( a.unpacked ) || fileIndex != h.NumFiles
         || ( SzBitWithVals_Check ( &h.db.FolderCRCs, 0 ) && h.db.FolderCRCs.Vals[ 0 ] != folderCrc ) )
        throw Error{ "7Z 数据块长度或 CRC 校验失败。", a.path };
    return int ( blocks.size () );
}
#endif // !ASTRA_SYSTEM_LZMA2

#ifdef ASTRA_NATIVE_7Z_ENC
// Estimate where resetting a dictionary is cheap. An anchor collision can
// affect the cuts only. All bytes are still encoded, checked and restored by
// ordinary LZMA2 decoders. The encoder never needs the source fingerprints.
std::vector<size_t> planLzmaBlocks (
    const QString& path, quint64 size, size_t block, size_t dict, const Engine& engine,
    const std::function<qint64 ( char*, qint64 )>& read
)
{
    // Limit the extra sequential pass to large, structured local data.
    if ( size < 2048 * MiB || size > ( quint64 ( 1 ) << 40 )
         || ( block != 64 * MiB && block != 128 * MiB && block != 256 * MiB ) || !dict || dict > block )
        return {};
#ifdef Q_OS_WIN
    const auto root = QStorageInfo ( path ).rootPath ();
    if ( root.isEmpty () || GetDriveTypeW ( qUtf16Printable ( QDir::toNativeSeparators ( root ) ) ) != DRIVE_FIXED )
        return {};
#endif
    checkCancel ( engine );
    if ( engine.progress )
        engine.progress ( 0, "正在分析重复数据" );
    const int n = int ( ( size + MiB - 1 ) / MiB );
    // Sample by content instead of absolute page alignment. A matching
    // sequence in an extent placed at a different sector can still vote.
    // With a long history or the shorter 128 MiB match search, a
    // sparser set of anchors is sufficient to price the split points.
    const unsigned bits = dict >= 192 * MiB || dict == 128 * MiB ? 10 : 8;
    const int perMiB = int ( MiB >> ( bits + 2 ) );
    std::vector<int> loss ( n + 1 );
    {
        // One recent occurrence per bucket. Skip constant spans whose
        // dictionary is inexpensive to restart (e.g. long zero runs).
        struct Anchor
        {
            quint64 key;
            quint64 offset;
        };
        std::vector<Anchor> last ( 1 << 20 );
        QByteArray buf ( 4 * MiB, Qt::Uninitialized );
        constexpr quint64 mul = 0x9e3779b97f4a7c15ULL;
        for ( quint64 off = 0; off < size; off += buf.size () )
        {
            checkCancel ( engine );
            const auto bytes = qint64 ( std::min<quint64> ( size - off, buf.size () ) );
            for ( qint64 done = 0; done < bytes; )
            {
                const auto got = read ( buf.data () + done, bytes - done );
                if ( got <= 0 )
                    throw Error{ "读取分块样本失败。", path };
                done += got;
            }
            for ( size_t i = 0; i + 64 <= size_t ( bytes ); i += 4 )
            {
                const char* p = buf.constData () + i;
                if ( ( qFromLittleEndian<quint64> ( p ) * mul >> ( 64 - bits ) ) != 13 )
                    continue;
                quint64 key = 0, different = 0, prev = 0;
                for ( int j = 0; j < 8; ++j )
                {
                    const auto x = qFromLittleEndian<quint64> ( p + j * 8 );
                    if ( j )
                        different |= x ^ prev;
                    prev = x;
                    key = std::rotl ( key, 11 ) + x * mul;
                }
                if ( !different )
                    continue;
                key = ( key ^ ( key >> 32 ) ) * mul;
                key ^= key >> 33;
                auto& old = last[ key & ( last.size () - 1 ) ];
                const auto pos = off + i;
                if ( key && old.key == key && pos - old.offset <= dict && pos / MiB != old.offset / MiB )
                {
                    // A matching pair votes against every MiB boundary
                    // separating its two pages. Accumulate in O(1).
                    ++loss[ old.offset / MiB + 1 ];
                    --loss[ pos / MiB + 1 ];
                }
                old = { key, pos };
            }
        }
    }
    std::partial_sum ( loss.begin (), loss.end (), loss.begin () );

    // Penalize extra resets. Require at least 3/4 of a block except at
    // EOF so jobs stay comparable in length, even on repetitive data.
    const int width = int ( block / MiB );
    const int minimum = width == 256 ? 208 : width * 3 / 4;
    const int penalty = perMiB * width / 64;
    constexpr auto infinity = std::numeric_limits<qint64>::max ();
    std::vector<qint64> cost ( n + 1, infinity );
    std::vector<int> prev ( n + 1 );
    qint64 fixed = 0;
    cost[ 0 ] = 0;
    for ( int i = minimum; i <= n; ++i )
    {
        if ( i % 4096 == 0 )
            checkCancel ( engine );
        if ( i < n && i % width == 0 )
            fixed += loss[ i ] + penalty;
        const int start = std::max ( 0, i - width );
        const int end = i == n ? i - 1 : i - minimum;
        int best = start;
        for ( int j = start + 1; j <= end; ++j )
            if ( cost[ j ] < cost[ best ] || ( i < n && cost[ j ] == cost[ best ] ) )
                best = j;
        if ( cost[ best ] != infinity )
        {
            prev[ i ] = best;
            cost[ i ] = cost[ best ] + ( i < n ? loss[ i ] + penalty : 0 );
        }
    }
    if ( fixed - cost[ n ] < qint64 ( n ) * perMiB / 1024 )
        return {};

    std::vector<size_t> lengths;
    for ( int i = n; i; i = prev[ i ] )
    {
        const auto end = i == n ? size : quint64 ( i ) * MiB;
        lengths.push_back ( size_t ( end - quint64 ( prev[ i ] ) * MiB ) );
    }
    std::reverse ( lengths.begin (), lengths.end () );
    return lengths;
}

qint64 tuneXzBlocks ( const QString& path, qint64 size, int level, int workers, CLzma2EncProps& properties )
{
    // A two-core host can still run two single-threaded hash-chain
    // encoders. Do this only for automatic mixed data with headroom.
    SevenPages pages = SevenPages::Encode;
    const auto method = sevenMethod ( path, size, level, std::max ( workers, 2 ), &pages );
    if ( workers < 2 && pages != SevenPages::Mixed )
        return 0;
    SevenMethodSpec spec;
    if ( method.isEmpty () || !parseSevenMethod ( method, level, spec ) || !spec.hasBlock || !spec.hasDict )
        return 0;
    if ( workers < 2 )
    {
        spec.blockBytes = 16 * MiB;
        spec.dictBytes  = 4 * MiB;
    }
    auto& lz = properties.lzmaProps;
    lz.dictSize = UInt32 ( spec.dictBytes );
    if ( spec.hasFb )
        lz.fb = spec.fb;
    if ( spec.hasLc )
        lz.lc = spec.lc;
    if ( spec.hasPb )
        lz.pb = spec.pb;
    if ( spec.hasMc )
        lz.mc = spec.mc;
    if ( pages != SevenPages::Encode )
        properties.planCopy = planStoredPages;
    if ( pages == SevenPages::Mixed )
    {
        lz.btMode = 0;
        lz.numHashBytes = 4;
    }
    return qint64 ( spec.blockBytes );
}

bool writeFastSeven (
    const QString&     part,
    const QStringList& inputs,
    const Pack&        s,
    const Engine&      engine,
    qint64*            inputBytes
)
{
    if ( engine.forceExternal || s.format != "7z" || !s.password.isEmpty () || s.volumeMiB > 0 || s.level < 0
         || s.level > 9 || inputs.isEmpty () )
        return false;
    SevenMethodSpec spec;
    if ( !parseSevenMethod ( s.method, s.level, spec ) )
        return false;

    initializeCrcTables ();

    std::vector<SevenItem> items;
    if ( !collectSevenItems ( items, inputs, engine, s ) )
        return false;

    // Partition into non-empty files first, then empty streams (0-byte files + dirs).
    // 7z maps UnPackInfo streams sequentially to entries with EmptyStream == 0.
    std::vector<SevenItem> ordered;
    ordered.reserve ( items.size () );
    quint64 totalBytes = 0;
    for ( auto& m : items )
    {
        if ( !m.directory && m.size > 0 )
        {
            if ( m.size > quint64 ( std::numeric_limits<qint64>::max () ) - totalBytes )
                return false;
            totalBytes += m.size;
            ordered.push_back ( std::move ( m ) );
        }
    }
    const size_t numNonEmpty = ordered.size ();
    for ( auto& m : items )
    {
        if ( m.directory || m.size == 0 )
            ordered.push_back ( std::move ( m ) );
    }
    const size_t numEmptyStreams = ordered.size () - numNonEmpty;

    // Plan folders according to solid / solidMiB settings.
    std::vector<SevenFolder> folders;
    if ( numNonEmpty > 0 )
    {
        if ( !s.solid )
        {
            folders.reserve ( numNonEmpty );
            for ( size_t i = 0; i < numNonEmpty; ++i )
            {
                SevenFolder f;
                f.itemIndices.push_back ( i );
                f.unpackSize = ordered[ i ].size;
                f.store      = spec.store;
                folders.push_back ( std::move ( f ) );
            }
        }
        else if ( s.solidMiB > 0 )
        {
            const quint64 limit = quint64 ( s.solidMiB ) * MiB;
            SevenFolder   current;
            current.store = spec.store;
            for ( size_t i = 0; i < numNonEmpty; ++i )
            {
                if ( !current.itemIndices.empty ()
                     && ( current.unpackSize >= limit || ordered[ i ].size > limit - current.unpackSize ) )
                {
                    folders.push_back ( std::move ( current ) );
                    current       = {};
                    current.store = spec.store;
                }
                current.itemIndices.push_back ( i );
                current.unpackSize += ordered[ i ].size;
            }
            if ( !current.itemIndices.empty () )
                folders.push_back ( std::move ( current ) );
        }
        else
        {
            SevenFolder f;
            f.store      = spec.store;
            f.unpackSize = totalBytes;
            f.itemIndices.reserve ( numNonEmpty );
            for ( size_t i = 0; i < numNonEmpty; ++i )
                f.itemIndices.push_back ( i );
            folders.push_back ( std::move ( f ) );
        }
    }

    // Choose worker budget and smart LZMA2 chunk/dict ratio (c <= 4*d).
    int cores = QThread::idealThreadCount ();
#ifdef Q_OS_WIN
    DWORD_PTR processMask{}, systemMask{};
    if ( GetProcessAffinityMask ( GetCurrentProcess (), &processMask, &systemMask ) )
        cores = std::min ( cores, std::popcount ( processMask ) );
#endif
    int maxThreads = spec.hasMt                                      ? spec.mt
                   : s.threads > 0                                   ? s.threads
                   : ( !s.independentThreads && engine.threads > 0 ) ? engine.threads
                                                                     : std::clamp ( cores, 1, 16 );
    maxThreads     = std::clamp ( maxThreads, 1, 64 );

    // Apply adaptive tuning only for automatic single-file large LZMA2 jobs when caller gave no explicit method.
    SevenPages pagePlan = SevenPages::Encode;
    const bool autoTune    = s.method.isEmpty () && s.solid && numNonEmpty == 1 && totalBytes >= 128 * MiB
                          && ( s.level == 5 || s.level == 9 ) && !spec.store && maxThreads >= 2;
    if ( autoTune )
    {
        int workers = std::min ( maxThreads / 2, 8 );
        if ( const size_t avail = availablePhysicalBytes (); avail > 0 )
            workers = std::min ( workers, int ( avail / ( 512 * MiB ) ) );
        if ( workers >= 2 )
        {
            SevenPages    useCopy = SevenPages::Encode;
            const QString tuned = sevenMethod ( ordered[ 0 ].path, qint64 ( totalBytes ), s.level, workers, &useCopy );
            if ( !tuned.isEmpty () )
            {
                SevenMethodSpec parsed;
                if ( parseSevenMethod ( tuned, s.level, parsed ) )
                {
                    spec        = parsed;
                    pagePlan    = useCopy;
                    // BT4 uses an encoder and a match finder per block. Allow
                    // more blocks on wide CPUs only if the working sets fit.
                    if ( useCopy == SevenPages::Structured && !spec.hasMt )
                    {
                        const bool wide = totalBytes >= 2048 * MiB && maxThreads >= 8 && !s.threads && !engine.threads;
                        const int jobs = wide && s.level == 9 ? maxThreads / 2 : 0;
                        const int fit = fitStructuredWorkers ( spec, engine, jobs, wide && s.level == 5 );
                        if ( !s.threads && ( s.independentThreads || !engine.threads ) )
                            maxThreads = std::clamp ( cores, 1, fit * 2 );
                        else
                            maxThreads = std::min ( maxThreads, fit * 2 );
                    }
                }
            }
        }
    }

#ifdef Q_OS_LINUX
    // Below four available CPUs, the usual thread budget cannot plan stored
    // pages. Allow two block workers only for automatic mixed binary input.
    if ( cores >= 1 && cores <= 3 && maxThreads == cores && !s.threads && !engine.threads && !spec.hasMt
         && s.method.isEmpty () && s.solid && ( !s.solidMiB || s.solidMiB == 512 ) && ( s.level == 5 || s.level == 9 )
         && !spec.store && numNonEmpty == 1 && totalBytes >= 128 * MiB && engine.memoryMiB >= 256
         && linuxEncoderHeadroom () >= 1024 * qint64 ( MiB ) )
    {
        SevenPages      useCopy = SevenPages::Encode;
        const QString   tuned   = sevenMethod ( ordered[ 0 ].path, qint64 ( totalBytes ), s.level, 2, &useCopy );
        SevenMethodSpec parsed;
        if ( useCopy == SevenPages::Mixed && parseSevenMethod ( tuned, s.level, parsed ) )
        {
            parsed.blockBytes = 16 * MiB;
            parsed.dictBytes  = 4 * MiB;
            spec              = parsed;
            pagePlan          = useCopy;
            maxThreads        = 2;
        }
    }
#endif

    // Sample the existing file list without walking the inputs twice. Independent
    // small files can run in parallel, but snapshots must share a dictionary.
    if ( s.method.isEmpty () && s.solid && !s.threads && ( !engine.threads || s.independentThreads )
         && ( s.level == 5 || s.level == 9 )
         && folders.size () == 1 && numNonEmpty >= 512 && totalBytes >= 4 * MiB && totalBytes < 128 * MiB
         && totalBytes / numNonEmpty <= 64 * 1024 )
    {
        QHash<qint64, QStringList> samples;
        for ( size_t i = 0; i < numNonEmpty; ++i )
        {
            checkCancel ( engine );
            const auto& item = ordered[ i ];
            if ( item.size > 64 * 1024 || ( samples.size () >= 16 && !samples.contains ( qint64 ( item.size ) ) ) )
                continue;
            auto& pair = samples[ qint64 ( item.size ) ];
            if ( pair.size () < 2 )
                pair.append ( item.path );
        }
        SevenMethodSpec parsed;
        const auto method = documentMethod ( samples, qint64 ( totalBytes ), qsizetype ( numNonEmpty ), s.level );
        if ( !method.isEmpty () && parseSevenMethod ( method, s.level, parsed ) )
        {
            // No explicit chunk size in the tuned method means solid, never auto-split.
            parsed.hasBlock = true;
            spec            = parsed;
        }
    }

    checkCancel ( engine );
    QFile file ( part );
    if ( !file.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
        throw Error{ "无法创建临时 7Z。", file.errorString () };
    auto cleanup = qScopeGuard (
        [ & ]
        {
            file.close ();
            file.remove ();
        }
    );

#ifdef Q_OS_WIN
    if ( engine.preallocate && spec.store && totalBytes >= 64 * MiB )
        reserveOutput ( file, qint64 ( totalBytes ) + 4096 );
#endif

    // Reserve 32 bytes for SignatureHeader at offset 0.
    constexpr char placeholder[ 32 ]{};
    if ( file.write ( placeholder, 32 ) != 32 )
        throw Error{ "无法写入 7Z 文件头。", file.errorString () };

    const size_t dictCap = maxDictionaryBytes ( engine );
    BoundedAlloc encAlloc ( dictCap, std::max<size_t> ( dictCap, 4 * 1024 * MiB ) );
    BufferedOut  out ( file, engine );

    quint64 doneBytes = 0;
    for ( auto& folder : folders )
    {
        checkCancel ( engine );
        const quint64    startPos = out.totalWritten ();
        FolderFeedStream feed ( ordered, folder.itemIndices, engine, doneBytes, totalBytes );

        if ( folder.store )
        {
            QByteArray copyBuf ( 2 * MiB, Qt::Uninitialized );
            for ( ;; )
            {
                size_t     got = size_t ( copyBuf.size () );
                const SRes rc  = FolderFeedStream::readThunk ( &feed, copyBuf.data (), &got );
                if ( rc != SZ_OK )
                {
                    if ( feed.error )
                        std::rethrow_exception ( feed.error );
                    throw Error{ "读取源文件失败。" };
                }
                if ( !got )
                    break;
                out.write ( copyBuf.constData (), got );
            }
            folder.packSize = out.totalWritten () - startPos;
        }
        else
        {
            std::unique_ptr<Byte[]> input;
            CLzma2EncHandle enc = Lzma2Enc_Create ( &encAlloc, &encAlloc );
            if ( !enc )
                throw Error{ "无法初始化 LZMA2 编码器。" };
            const auto destroyEnc = qScopeGuard (
                [ enc ]
                {
                    Lzma2Enc_Destroy ( enc );
                }
            );

            CLzma2EncProps props;
            Lzma2EncProps_Init ( &props );
            props.lzmaProps.level    = s.level;
            props.lzmaProps.dictSize = UInt32 (
                std::min<quint64> ( spec.hasDict ? spec.dictBytes : defaultDictForLevel ( s.level ), 1u << 30 )
            );
            if ( folder.unpackSize < props.lzmaProps.dictSize )
                props.lzmaProps.dictSize = UInt32 ( roundUpDict ( folder.unpackSize ) );
            if ( spec.hasFb )
                props.lzmaProps.fb = spec.fb;
            if ( spec.hasLc )
                props.lzmaProps.lc = spec.lc;
            if ( spec.hasLp )
                props.lzmaProps.lp = spec.lp;
            if ( spec.hasPb )
                props.lzmaProps.pb = spec.pb;
            if ( spec.hasMc )
                props.lzmaProps.mc = spec.mc;
            if ( spec.bt3 )
            {
                props.lzmaProps.btMode       = 1;
                props.lzmaProps.numHashBytes = 3;
            }
            if ( spec.hasAlgo )
                props.lzmaProps.algo = spec.algo;
            props.lzmaProps.reduceSize = folder.unpackSize;

            // Choose blockSize for parallel encode/decode while guaranteeing c <= 4*d.
            if ( spec.hasBlock )
            {
                props.blockSize = spec.blockBytes ? spec.blockBytes : LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID;
            }
            else if ( folder.unpackSize >= 8 * MiB && maxThreads >= 2 )
            {
                const int     workers  = std::max ( 1, maxThreads / 2 );
                const quint64 dict     = props.lzmaProps.dictSize;
                const quint64 maxChunk = std::min<quint64> ( dict * 4, 64 * MiB );
                const quint64 target   = std::max<quint64> ( 4 * MiB, ( folder.unpackSize + workers - 1 ) / workers );
                const quint64 chunk    = std::min ( maxChunk, ( ( target + MiB - 1 ) / MiB ) * MiB );
                props.blockSize        = chunk;
            }
            else
            {
                props.blockSize = LZMA2_ENC_PROPS_BLOCK_SIZE_AUTO;
            }

            // Enforce c <= 4*d when blockSize is finite so Ark/7-Zip/AstraZip cross-extract in parallel.
            if ( props.blockSize != LZMA2_ENC_PROPS_BLOCK_SIZE_AUTO
                 && props.blockSize != LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID )
            {
                const quint64 minDict = ( props.blockSize + 3 ) / 4;
                if ( !spec.hasDict && props.lzmaProps.dictSize < minDict )
                    props.lzmaProps.dictSize = UInt32 ( roundUpDict ( minDict ) );
                else if ( spec.hasDict && props.blockSize > quint64 ( props.lzmaProps.dictSize ) * 4 )
                    props.blockSize = quint64 ( props.lzmaProps.dictSize ) * 4;
            }

            const bool mixedBinary = pagePlan == SevenPages::Mixed;
            if ( pagePlan != SevenPages::Encode )
                props.planCopy = planStoredPages;
            if ( mixedBinary )
            {
                props.lzmaProps.btMode       = 0;
                props.lzmaProps.numHashBytes = 4;
            }
            props.numTotalThreads      = maxThreads;
            props.lzmaProps.numThreads = maxThreads >= 2 && !mixedBinary ? 2 : 1;
            if ( props.blockSize != LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID && props.blockSize != 0 && maxThreads >= 2 )
            {
                const int matchThreads    = props.lzmaProps.numThreads;
                props.numBlockThreads_Max = std::max ( 1, maxThreads / matchThreads );
                if ( mixedBinary )
                {
                    // MT buffers and the HC4 chain are per block worker. Reusing
                    // the full CPU count for huge chunks can otherwise exhaust RAM.
                    const size_t freeBytes = availablePhysicalBytes ();
                    const size_t target    = std::min ( encAlloc.maxTotal / 2, freeBytes ? freeBytes / 2 : 2048 * MiB );
                    const size_t perWorker =
                        16 * MiB + 10 * size_t ( props.lzmaProps.dictSize ) + 3 * size_t ( props.blockSize );
                    props.numBlockThreads_Max = std::clamp ( int ( target / perWorker ), 1, props.numBlockThreads_Max );
                }
            }
            else
            {
                props.numBlockThreads_Max = 1;
            }
            Lzma2EncProps_Normalize ( &props );

            if ( Lzma2Enc_SetProps ( enc, &props ) != SZ_OK )
                throw Error{ "LZMA2 编码参数无效。" };
            Lzma2Enc_SetDataSize ( enc, folder.unpackSize );
            folder.lzma2Prop = Lzma2Enc_WriteProperties ( enc );

            if ( s.solid && s.method.isEmpty () && !s.threads && ( s.independentThreads || !engine.threads ) )
                input = feed.prefetch ( folder.unpackSize, maxThreads );
            OutStreamSink  sink ( out );
            CancelProgress prog ( engine );
            std::vector<size_t> lengths;
            if ( pagePlan == SevenPages::Structured && !s.threads && !engine.threads
                 && !input && numNonEmpty == 1 && props.numBlockThreads_Reduced >= 2
                 && totalBytes >= 2048 * MiB && sizeof ( size_t ) == 8 )
            {
                SourceReader source ( engine.sharedSources );
                source.open ( ordered.front () );
                lengths = planLzmaBlocks (
                    ordered.front ().path, totalBytes, size_t ( props.blockSize ), props.lzmaProps.dictSize, engine,
                    [ & ] ( char* buf, qint64 count ) { return qint64 ( source.read ( buf, size_t ( count ) ) ); }
                );
                source.close ();
            }
            const SRes rc = Lzma2Enc_Encode2Plan (
                enc, &sink, nullptr, nullptr, input ? nullptr : &feed,
                input.get (), input ? size_t ( folder.unpackSize ) : 0, &prog, lengths.data (), lengths.size ()
            );
            if ( feed.error )
                std::rethrow_exception ( feed.error );
            if ( sink.error )
                std::rethrow_exception ( sink.error );
            if ( rc == SZ_ERROR_PROGRESS || ( engine.cancelled && engine.cancelled () ) )
                throw Error{ "已取消", {}, Error::Cancelled };
            if ( rc != SZ_OK )
                throw Error{ "LZMA2 编码失败。", QString::number ( rc ) };

            folder.packSize = sink.written;
            if ( input )
                feed.report ( doneBytes + folder.unpackSize );
        }
        doneBytes += folder.unpackSize;
    }

    // Build metadata header; compress into kEncodedHeader when large and not Store.
    // Keep fixed-width metadata ahead of the UTF-16 name table in large
    // compressed headers. Property arrays retain the original item order.
    const bool compactHeader = !spec.store && numNonEmpty >= 512;
    QByteArray rawHeader;
    buildRawHeader ( rawHeader, folders, ordered, numNonEmpty, numEmptyStreams, compactHeader );
    const quint64 dataEnd    = out.totalWritten ();
    QByteArray    nextHeader = rawHeader;

    if ( !spec.store && rawHeader.size () > 4096 )
    {
        QByteArray      packedHdr;
        MemOutSink      hdrSink ( packedHdr );
        CLzma2EncHandle enc = Lzma2Enc_Create ( &encAlloc, &encAlloc );
        if ( enc )
        {
            const auto destroyEnc = qScopeGuard (
                [ enc ]
                {
                    Lzma2Enc_Destroy ( enc );
                }
            );
            CLzma2EncProps hp;
            Lzma2EncProps_Init ( &hp );
            hp.lzmaProps.level      = 5;
            hp.lzmaProps.dictSize   = UInt32 ( roundUpDict ( quint64 ( rawHeader.size () ) ) );
            hp.lzmaProps.numThreads = 1;
            if ( compactHeader )
            {
                // Pair the low/high bytes of UTF-16 code units. Bound match
                // search on repetitive paths and retain the SDK's BT4 finder.
                hp.lzmaProps.lc = 0;
                hp.lzmaProps.lp = 1;
                hp.lzmaProps.pb = 1;
                hp.lzmaProps.fb = 29;
                hp.lzmaProps.mc = 32;
            }
            hp.numTotalThreads     = 1;
            hp.numBlockThreads_Max = 1;
            hp.blockSize           = LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID;
            Lzma2EncProps_Normalize ( &hp );
            if ( Lzma2Enc_SetProps ( enc, &hp ) == SZ_OK )
            {
                const Byte hdrProp = Lzma2Enc_WriteProperties ( enc );
                if ( Lzma2Enc_Encode2 (
                         enc,
                         &hdrSink,
                         nullptr,
                         nullptr,
                         nullptr,
                         reinterpret_cast<const Byte*> ( rawHeader.constData () ),
                         size_t ( rawHeader.size () ),
                         nullptr
                     ) == SZ_OK
                     && packedHdr.size () < rawHeader.size () )
                {
                    out.write ( packedHdr.constData (), size_t ( packedHdr.size () ) );
                    nextHeader.clear ();
                    nextHeader.append ( char ( 0x17 ) ); // kEncodedHeader
                    nextHeader.append ( char ( 0x06 ) ); // kPackInfo
                    writeVarInt ( nextHeader, dataEnd ); // PackPos relative to byte 32
                    writeVarInt ( nextHeader, 1 );
                    nextHeader.append ( char ( 0x09 ) ); // kSize
                    writeVarInt ( nextHeader, quint64 ( packedHdr.size () ) );
                    nextHeader.append ( char ( 0x00 ) ); // kEnd PackInfo
                    nextHeader.append ( char ( 0x07 ) ); // kUnPackInfo
                    nextHeader.append ( char ( 0x0B ) ); // kFolder
                    writeVarInt ( nextHeader, 1 );
                    nextHeader.append ( char ( 0x00 ) ); // External = 0
                    writeVarInt ( nextHeader, 1 );       // NumCoders = 1
                    nextHeader.append ( char ( 0x21 ) ); // has props, id size 1
                    nextHeader.append ( char ( 0x21 ) ); // LZMA2
                    writeVarInt ( nextHeader, 1 );       // PropsSize = 1
                    nextHeader.append ( char ( hdrProp ) );
                    nextHeader.append ( char ( 0x0C ) ); // kCodersUnPackSize
                    writeVarInt ( nextHeader, quint64 ( rawHeader.size () ) );
                    nextHeader.append ( char ( 0x0A ) ); // kCRC
                    nextHeader.append ( char ( 0x01 ) ); // AllAreDefined
                    writeU32LE (
                        nextHeader,
                        libdeflate_crc32 ( 0, rawHeader.constData (), size_t ( rawHeader.size () ) )
                    );
                    nextHeader.append ( char ( 0x00 ) ); // kEnd UnPackInfo
                    nextHeader.append ( char ( 0x00 ) ); // kEnd EncodedHeader
                }
            }
        }
    }

    const quint64 nextHeaderOffset = out.totalWritten ();
    const quint64 nextHeaderSize   = quint64 ( nextHeader.size () );
    const quint32 nextHeaderCrc    = libdeflate_crc32 ( 0, nextHeader.constData (), size_t ( nextHeader.size () ) );
    out.write ( nextHeader.constData (), size_t ( nextHeader.size () ) );
    out.flush ();

    // Write final 32-byte SignatureHeader at offset 0.
    unsigned char sig[ 32 ]{};
    sig[ 0 ]               = '7';
    sig[ 1 ]               = 'z';
    sig[ 2 ]               = 0xBC;
    sig[ 3 ]               = 0xAF;
    sig[ 4 ]               = 0x27;
    sig[ 5 ]               = 0x1C;
    sig[ 6 ]               = 0; // Major version
    sig[ 7 ]               = 4; // Minor version
    const quint64 leOffset = qToLittleEndian ( nextHeaderOffset );
    const quint64 leSize   = qToLittleEndian ( nextHeaderSize );
    const quint32 leCrc    = qToLittleEndian ( nextHeaderCrc );
    std::memcpy ( sig + 12, &leOffset, 8 );
    std::memcpy ( sig + 20, &leSize, 8 );
    std::memcpy ( sig + 28, &leCrc, 4 );
    const quint32 startCrc = qToLittleEndian ( libdeflate_crc32 ( 0, sig + 12, 20 ) );
    std::memcpy ( sig + 8, &startCrc, 4 );

    if ( !file.seek ( 0 ) || file.write ( reinterpret_cast<const char*> ( sig ), 32 ) != 32 || !file.flush () )
        throw Error{ "无法完成 7Z 文件头写入。", file.errorString () };
    file.close ();
    if ( file.error () != QFileDevice::NoError )
        throw Error{ "无法关闭 7Z 文件。", file.errorString () };
    checkCancel ( engine );
    if ( inputBytes )
        *inputBytes = qint64 ( totalBytes );
    cleanup.dismiss ();
    return true;
}
#endif // ASTRA_NATIVE_7Z_ENC
} // namespace az::detail
