// Parallel LZMA2 block decoding and pure C/ASM standard 7z container writing.
// Uses the public-domain 7-Zip LZMA SDK directly in-process (zero 7z.exe spawn).
#include "seven_blocks.h"

#include "adaptive.h"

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
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSet>
#include <QStringDecoder>
#include <QtEndian>
#include <QThread>
#include <QThreadPool>
#include <vector>
#include <zlib.h>

#ifdef Q_OS_WIN
// clang-format off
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
#include "third_party/lzma/Lzma2Enc.h"
#endif

namespace az::detail
{
namespace
{
constexpr size_t MiB = size_t ( 1 ) << 20;

void checkCancel ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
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
    quint32     crc = 0;
};

size_t decoderBudgetBytes ( const Engine& engine )
{
    // Strictly respect explicitly lowered memory budgets (e.g. 16 MiB tests).
    const size_t configured = size_t ( std::max ( engine.memoryMiB, 16 ) ) * MiB;
    if ( engine.memoryMiB < 384 )
        return configured;
    const size_t dictCap = maxDictionaryBytes ( engine );
    size_t       cap =
        std::min<size_t> ( 2048 * MiB, dictCap <= ( std::numeric_limits<size_t>::max () / 2 ) ? dictCap * 2 : dictCap );
    if ( const size_t avail = availablePhysicalBytes (); avail > 0 )
        cap = std::min ( cap, avail / 2 );
    return std::max ( configured, cap );
}

// A compressed chunk with a reset probability model does not necessarily
// reset the dictionary. Split only where the SDK reports a new block.
bool plan ( const Byte* p, size_t bytes, size_t total, std::vector<Block>& blocks, const Engine& engine )
{
    CLzma2Dec parser{};
    Lzma2Dec_Init ( &parser );
    size_t pos = 0, start = 0, produced = 0;
    while ( pos < bytes )
    {
        size_t    n     = bytes - pos;
        const int state = Lzma2Dec_Parse ( &parser, total - parser.decoder.dicPos, p + pos, &n, 1 );
        if ( !n || parser.decoder.dicPos > total )
            return false;
        pos += n;
        const bool end = state == LZMA_STATUS_FINISHED_WITH_MARK;
        if ( !end && state != LZMA2_PARSE_STATUS_NEW_BLOCK )
        {
            if ( state != LZMA2_PARSE_STATUS_NEW_CHUNK )
                return false;
            continue;
        }
        checkCancel ( engine );
        const size_t stop = pos - ( end ? 0 : 1 );
        if ( stop > start )
        {
            if ( parser.decoder.dicPos <= produced || blocks.size () >= 65536 )
                return false;
            blocks.push_back ( { p + start, stop - start, parser.decoder.dicPos - produced, produced } );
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

// An independent LZMA2 block can be much larger than its dictionary. Keep
// only a rolling dictionary per worker. The caller writes each completed
// span. No worker waits for a writer during unwinding.
struct Window
{
    CLzma2Dec               state{};
    ISzAllocPtr             alloc = nullptr;
    std::unique_ptr<Byte[]> buffer;
    size_t                  index = 0, consumed = 0, produced = 0, start = 0, bytes = 0, stepMax = 2 * MiB;
    quint32                 crc = 0;
    bool                    ok  = false;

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
    bool step ( const Block& b, bool last )
    {
        auto& d = state.decoder;
        if ( d.dicPos == d.dicBufSize )
            d.dicPos = 0;
        start           = d.dicPos;
        bytes           = std::min ( { stepMax, d.dicBufSize - start, b.size - produced } );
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
        crc = libdeflate_crc32 ( crc, buffer.get () + start, bytes );
        return produced < b.size || consumed == b.packed;
    }
};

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
    const SevenWriteAt& writeAt
)
{
    const size_t stepSize = ( a.unpacked >= 64 * qint64 ( MiB ) && window >= 8 * MiB ) ? 4 * MiB : 2 * MiB;
    auto         workers  = std::make_unique<Window[]> ( count );
    for ( int i = 0; i < count; ++i )
    {
        auto& w   = workers[ i ];
        w.alloc   = alloc;
        w.stepMax = stepSize;
        if ( Lzma2Dec_AllocateProbs ( &w.state, prop, alloc ) != SZ_OK || w.state.decoder.prop.dicSize > window )
            return 0;
        w.buffer                   = std::make_unique_for_overwrite<Byte[]> ( window );
        w.state.decoder.dic        = w.buffer.get ();
        w.state.decoder.dicBufSize = window;
        w.reset ( size_t ( i ) );
    }
    std::atomic<quint32> ready{ 0 };
    QSemaphore           wake;
    // Destruction joins all outstanding slices before releasing any of the
    // dictionaries, the mapped input or the completion signal on any exit.
    QThreadPool pool;
    pool.setMaxThreadCount ( count );
    auto launch = [ & ] ( int i )
    {
        pool.start (
            [ &, i ]
            {
                auto& w = workers[ i ];
                w.ok    = w.step ( blocks[ w.index ], w.index + 1 == blocks.size () );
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
            if ( !w.ok )
                throw Error{ "LZMA2 数据块损坏。", a.path };
            auto&       b        = blocks[ w.index ];
            const auto  size     = w.bytes;
            const auto  offset   = b.offset + w.produced - size;
            const auto* data     = reinterpret_cast<const char*> ( w.buffer.get () + w.start );
            const bool  complete = w.produced == b.size;
            // With room for two spans the next decode can only read this
            // span, even on wrap-around. Do not touch w again until notified.
            const bool overlap = writeAt && !complete && window >= 2 * stepSize;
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
                w.reset ( next++ );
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
    quint32             folderCrc  = 0;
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
        close ();
    }
    void close ()
    {
#ifdef Q_OS_WIN
        if ( handle != INVALID_HANDLE_VALUE )
        {
            if ( shared && item )
                verifyWin ();
            CloseHandle ( handle );
            handle = INVALID_HANDLE_VALUE;
        }
#else
        if ( fd >= 0 )
        {
            if ( item )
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

quint32 combineCrc64 ( quint32 crc1, quint32 crc2, quint64 len2 )
{
    constexpr quint64 maxChunk = 1ULL << 30;
    if ( len2 <= maxChunk )
        return quint32 ( crc32_combine ( crc1, crc2, z_off_t ( len2 ) ) );
    quint64 left = len2;
    while ( left > maxChunk )
    {
        crc1 = quint32 ( crc32_combine ( crc1, 0, z_off_t ( maxChunk ) ) );
        left -= maxChunk;
    }
    return quint32 ( crc32_combine ( crc1, 0, z_off_t ( left ) ) ) ^ crc2;
}

struct FolderFeedStream : ISeqInStream
{
    std::vector<SevenItem>&    items;
    const std::vector<size_t>& indices;
    const Engine&              engine;
    SourceReader               reader;
    size_t                     pos      = 0;
    quint64                    left     = 0;
    quint32                    fileCrc  = 0;
    quint32                    totalCrc = 0;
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
                        self->totalCrc =
                            self->pos == 1 ? self->fileCrc : combineCrc64 ( self->totalCrc, self->fileCrc, prev.size );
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
                self->totalCrc =
                    self->pos == 1 ? self->fileCrc : combineCrc64 ( self->totalCrc, self->fileCrc, prev.size );
                self->fileCrc = 0;
                self->reader.close ();
                ++self->pos;
            }
            *size = filled;
            if ( self->engine.progress )
            {
                const int pct = std::min ( 99, int ( 100.0 * double ( self->done ) / double ( self->grand ) ) );
                if ( pct > self->lastPct )
                    self->engine.progress ( self->lastPct = pct, "正在压缩 7Z" );
            }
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
    size_t                          numEmptyStreams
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
    }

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

    hdr.append ( char ( 0x00 ) ); // kEnd (FilesInfo)
    hdr.append ( char ( 0x00 ) ); // kEnd (Header)
}
#endif // ASTRA_NATIVE_7Z_ENC
} // namespace

#ifndef ASTRA_SYSTEM_LZMA2
int decodeSevenBlocks ( const Archive& a, const Engine& engine, const SevenWrite& write, const SevenWriteAt& writeAt )
{
    if ( !a.nativeSeven || a.format != "7z" || a.encrypted || engine.forceExternal || a.unpacked < 8 * qint64 ( MiB )
         || a.size <= 32 || quint64 ( a.size ) > PTRDIFF_MAX || quint64 ( a.unpacked ) > PTRDIFF_MAX
         || engine.memoryMiB < 16 || engine.threads == 1 || !a.method.startsWith ( "LZMA2" ) )
        return 0;
    const int limit =
        std::min ( QThread::idealThreadCount (), engine.threads > 0 ? std::min ( engine.threads, 32 ) : 32 );
    if ( limit < 2 )
        return 0;
    QFile file ( a.source () );
    if ( !file.open ( QIODevice::ReadOnly ) || file.size () != a.size )
        return 0;
    const auto data = file.map ( 0, a.size );
    if ( !data )
        return 0;
    static std::once_flag crcTables;
    std::call_once ( crcTables, CrcGenerateTable );

    const size_t dictCap = maxDictionaryBytes ( engine );
    const size_t budget  = decoderBudgetBytes ( engine );
    // Respect Options.maxDictionaryGiB per single allocation instead of the old 16 MiB cap.
    BoundedAlloc alloc ( dictCap, std::max ( dictCap, budget ) );

    Mapping stream ( data, size_t ( a.size ) );
    Header  header ( &alloc );
    auto&   h = header.info;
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
    std::vector<Block> blocks;
    if ( !plan ( data + h.dataPos, size_t ( h.db.PackPositions[ 1 ] ), size_t ( a.unpacked ), blocks, engine ) )
        return 0;
    size_t largest = 1;
    for ( const auto& b : blocks )
        largest = std::max ( largest, b.size );
    // The writer can retain 16 two-MiB batches for small files.
    const size_t reserve = write && a.files >= 16 && budget >= 96 * MiB ? 32 * MiB : 0;
    const size_t work    = budget > reserve ? budget - reserve : budget;
    const int    count   = std::min ( { limit, int ( blocks.size () ), int ( work / ( largest + 65536 ) ) } );
    const bool   single  = h.NumFiles == 1;
    if ( single && ( !write || writeAt ) && largest <= size_t ( std::numeric_limits<z_off_t>::max () )
         && !SzArEx_IsDir ( &h, 0 ) && SzBitWithVals_Check ( &h.CRCs, 0 ) && h.UnpackPositions[ 0 ] == 0
         && h.UnpackPositions[ 1 ] == UInt64 ( a.unpacked ) )
    {
        // As in Lzma2Dec_GetOldProps. Use at least one handoff interval for
        // small dictionaries, while preserving the SDK's distance checks.
        const size_t dict = prop == 40 ? UINT32_MAX : ( size_t ( 2 | ( prop & 1 ) ) << ( prop / 2 + 11 ) );
        if ( dict > dictCap )
            return 0;
        size_t    window  = std::max ( 2 * MiB, dict );
        const int streams = std::min ( { limit, int ( blocks.size () ), int ( work / ( window + 65536 ) ) } );
        if ( streams >= 2 && streams > count )
        {
            const size_t desired = ( a.unpacked >= 64 * qint64 ( MiB ) && window >= 8 * MiB ) ? 8 * MiB : 4 * MiB;
            if ( writeAt && size_t ( streams ) * ( desired + 65536 ) <= work )
                window = std::max ( window, desired );
            return streamSingle ( a, engine, h, blocks, prop, window, streams, &alloc, write, writeAt );
        }
    }
    if ( count < 2 )
        return 0;

    // Recycle bounded buffers. The consumer commits bytes in input order,
    // so a file may cross blocks and a block may span thousands of files.
    // Spare slots let busy workers start the following wave while the
    // consumer is still writing earlier blocks to disk.
    const auto  capacity = std::min ( { size_t ( count * 2 ), blocks.size (), work / ( largest + 65536 ) } );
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

    static std::once_flag crcTables;
    std::call_once ( crcTables, CrcGenerateTable );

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
    const bool autoTune = s.method.isEmpty () && s.solid && numNonEmpty == 1 && totalBytes >= 128 * MiB
                       && ( s.level == 5 || s.level == 9 ) && !spec.store && maxThreads >= 2;
    if ( autoTune )
    {
        int workers = std::min ( maxThreads / 2, 8 );
        if ( const size_t avail = availablePhysicalBytes (); avail > 0 )
            workers = std::min ( workers, int ( avail / ( 512 * MiB ) ) );
        if ( workers >= 2 )
        {
            const QString tuned = sevenMethod ( ordered[ 0 ].path, qint64 ( totalBytes ), s.level, workers );
            if ( !tuned.isEmpty () )
            {
                SevenMethodSpec parsed;
                if ( parseSevenMethod ( tuned, s.level, parsed ) )
                    spec = parsed;
            }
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
            folder.packSize  = out.totalWritten () - startPos;
            folder.folderCrc = feed.totalCrc;
        }
        else
        {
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

            props.numTotalThreads      = maxThreads;
            props.lzmaProps.numThreads = maxThreads >= 2 ? 2 : 1;
            if ( props.blockSize != LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID && props.blockSize != 0 && maxThreads >= 2 )
            {
                const int matchThreads    = props.lzmaProps.numThreads;
                props.numBlockThreads_Max = std::max ( 1, maxThreads / matchThreads );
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

            OutStreamSink  sink ( out );
            CancelProgress prog ( engine );
            const SRes     rc = Lzma2Enc_Encode2 ( enc, &sink, nullptr, nullptr, &feed, nullptr, 0, &prog );
            if ( feed.error )
                std::rethrow_exception ( feed.error );
            if ( sink.error )
                std::rethrow_exception ( sink.error );
            if ( rc == SZ_ERROR_PROGRESS || ( engine.cancelled && engine.cancelled () ) )
                throw Error{ "已取消", {}, Error::Cancelled };
            if ( rc != SZ_OK )
                throw Error{ "LZMA2 编码失败。", QString::number ( rc ) };

            folder.packSize  = sink.written;
            folder.folderCrc = feed.totalCrc;
        }
        doneBytes += folder.unpackSize;
    }

    // Build metadata header; compress into kEncodedHeader when large and not Store.
    QByteArray rawHeader;
    buildRawHeader ( rawHeader, folders, ordered, numNonEmpty, numEmptyStreams );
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
            hp.numTotalThreads      = 1;
            hp.numBlockThreads_Max  = 1;
            hp.blockSize            = LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID;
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
