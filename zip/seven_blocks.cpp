// Parallel LZMA2 block scheduling for normal single-stream solid 7z archives.
// The 7-Zip SDK parses both the container and the dictionary reset boundaries.
#include "seven_blocks.h"
#include "third_party/lzma/7z.h"
#include "third_party/lzma/7zCrc.h"
#include "third_party/lzma/Lzma2Dec.h"
#include <libdeflate.h>
#include <zlib.h>
#include <QFile>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#include <excpt.h>
#endif

namespace az::detail
{
namespace
{
constexpr size_t MiB = 1 << 20;
const ISzAlloc alloc{
    [] ( ISzAllocPtr, size_t n ) -> void* { return n <= 16 * MiB ? std::malloc ( n ) : nullptr; },
    [] ( ISzAllocPtr, void* block ) { std::free ( block ); }
};

struct Mapping : ILookInStream
{
    const Byte*    data;
    size_t         size;
    mutable size_t pos = 0;
    Mapping ( const Byte* address, size_t length )
        : data ( address ), size ( length )
    {
        Look = [] ( ILookInStreamPtr s, const void** p, size_t* n ) -> SRes
        {
            auto m = static_cast<const Mapping*> ( s );
            *n = std::min ( *n, m->size - m->pos );
            *p = m->data + m->pos;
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
            auto m = static_cast<const Mapping*> ( s );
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
    CSzArEx info;
    Header () { SzArEx_Init ( &info ); }
    ~Header () { SzArEx_Free ( &info, &alloc ); }
};

struct Block
{
    const Byte* input;
    size_t packed, size, offset;
    quint32 crc = 0;
};
void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

// A compressed chunk with a reset probability model does not necessarily
// reset the dictionary. Split only where the SDK reports a new block.
bool plan ( const Byte* p, size_t bytes, size_t total, std::vector<Block>& blocks, const Engine& engine,
            size_t maxBlock, size_t& copied )
{
    CLzma2Dec parser{};
    Lzma2Dec_Init ( &parser );
    size_t pos = 0, start = 0, produced = 0;
    while ( pos < bytes )
    {
        size_t n = bytes - pos;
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
        check ( engine );
        const size_t stop = pos - ( end ? 0 : 1 );
        if ( stop > start )
        {
            if ( parser.decoder.dicPos <= produced || blocks.size () >= 65536 )
                return false;
            blocks.push_back ( { p + start, stop - start, parser.decoder.dicPos - produced, produced } );
            produced = parser.decoder.dicPos;
            start = stop;
        }
        if ( end )
            return pos == bytes && produced == total && blocks.size () >= 2;
    }
    return false;
}
struct Slot
{
    std::unique_ptr<Byte[]> data;
    QSemaphore ready;
    quint32 crc = 0;
    bool ok = false;
};

// An independent block can be much larger than its dictionary. Each worker
// retains either a private ring or a view of the previous dictionary plus
// new output. Only the controller touches QFile and switches views.
struct Window
{
    CLzma2Dec state{};
    std::unique_ptr<Byte[]> buffer;
    size_t index = 0, consumed = 0, produced = 0, start = 0, bytes = 0;
    quint32 crc = 0;
    bool ok = false;
    bool ioError = false;

    ~Window () { Lzma2Dec_FreeProbs ( &state, &alloc ); }
    void reset ( size_t block )
    {
        Lzma2Dec_Init ( &state );
        index = block;
        consumed = produced = crc = 0;
    }
#if defined( __MINGW64__ ) && defined( __x86_64__ )
    // Keep one call inside the SEH scope. Inlined cold branches can otherwise
    // be emitted beyond the lexical end of MinGW's exception table.
    __attribute__((noinline, noclone))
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
        const bool end = last && produced + bytes == b.size;
        size_t n = b.packed - consumed;
        ELzmaStatus status{};
        const auto rc = Lzma2Dec_DecodeToDic ( &state, start + bytes, b.input + consumed, &n,
                                                end ? LZMA_FINISH_END : LZMA_FINISH_ANY, &status );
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
    return info->ExceptionRecord->ExceptionCode == EXCEPTION_IN_PAGE_ERROR
               ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH;
}
__attribute__((noinline, noclone))
#endif
void decodeWindow ( Window& w, const Block& b, bool last )
{
#if defined( __MINGW64__ ) && defined( __x86_64__ )
    volatile bool finished = false;
    __try1 ( azSevenIoFilter )
    w.ok = w.step ( b, last );
    finished = true;
    __except1
    w.ioError = !finished;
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

int streamSingle ( const Archive& a, const Engine& engine, const CSzArEx& h, std::vector<Block>& blocks,
                   Byte prop, size_t window, int count, const SevenWrite& write, const SevenWriteAt& writeAt,
                   const SevenStage& prepare, size_t viewSize )
{
    auto workers = std::make_unique<Window[]> ( count );
    for ( int i = 0; i < count; ++i )
    {
        auto& w = workers[ i ];
        if ( Lzma2Dec_AllocateProbs ( &w.state, prop, &alloc ) != SZ_OK || w.state.decoder.prop.dicSize > window )
            return 0;
        w.reset ( size_t ( i ) );
    }
    QFile* stage = viewSize ? prepare () : nullptr;
    std::atomic<quint32> ready{ 0 };
    QSemaphore wake;
    // Destruction joins all outstanding slices before releasing any of the
    // dictionaries, the mapped input or the completion signal on any exit.
    QThreadPool pool;
    pool.setMaxThreadCount ( count );
    auto launch = [ & ] ( int i )
    {
        auto& worker = workers[ i ];
        auto& dic = worker.state.decoder;
        if ( stage && !worker.buffer )
        {
            const auto& b = blocks[ worker.index ];
            // The SDK keeps absolute probability/position state. Rebase only
            // the storage and keep precisely the reachable match history.
            const size_t history = std::min<size_t> ( worker.produced, dic.prop.dicSize );
            dic.dicPos = history;
            dic.dicBufSize = std::min ( viewSize, history + b.size - worker.produced );
            dic.dic = stage->map ( qint64 ( b.offset + worker.produced - history ), qint64 ( dic.dicBufSize ) );
            if ( !dic.dic && worker.produced )
                throw Error{ "无法继续映射解压文件。", a.path };
        }
        if ( !worker.buffer && !dic.dic )
        {
            worker.buffer = std::make_unique_for_overwrite<Byte[]> ( window );
            dic.dic = worker.buffer.get ();
            dic.dicBufSize = window;
        }
        pool.start ( [ &, i ]
        {
            auto& w = workers[ i ];
            decodeWindow ( w, blocks[ w.index ], w.index + 1 == blocks.size () );
            if ( !ready.fetch_or ( quint32 ( 1 ) << i ) )
                wake.release ();
        } );
    };
    for ( int i = 0; i < count; ++i )
        launch ( i );
    size_t next = size_t ( count ), finished = 0, total = 0;
    int previous = -1;
    while ( finished < blocks.size () )
    {
        while ( !wake.tryAcquire ( 1, 40 ) )
            check ( engine );
        const auto mask = ready.exchange ( 0 );
        for ( int i = 0; i < count; ++i )
        {
            if ( !( mask & ( quint32 ( 1 ) << i ) ) )
                continue;
            check ( engine );
            auto& w = workers[ i ];
            if ( w.ioError )
                throw Error{ "解压时发生磁盘读写错误。", a.path };
            if ( !w.ok )
                throw Error{ "LZMA2 数据块损坏。", a.path };
            auto& b = blocks[ w.index ];
            const auto size = w.bytes;
            const auto offset = b.offset + w.produced - size;
            const auto* data = w.buffer ? reinterpret_cast<const char*> ( w.buffer.get () + w.start ) : nullptr;
            const bool complete = w.produced == b.size;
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
                w.reset ( next++ );
            }
            launch ( i );
        }
        const int percent = int ( 100.0 * total / a.unpacked );
        if ( engine.progress && percent != previous )
            engine.progress ( previous = percent, a.name () );
    }
    check ( engine );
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
} // namespace

int decodeSevenBlocks ( const Archive& a, const Engine& engine, const SevenWrite& write, const SevenWriteAt& writeAt,
                        const SevenStage& prepare )
{
    if ( !a.nativeSeven || a.format != "7z" || a.encrypted || engine.forceExternal
         || a.unpacked < 8 * qint64 ( MiB ) || a.size <= 32 || quint64 ( a.size ) > PTRDIFF_MAX
         || quint64 ( a.unpacked ) > PTRDIFF_MAX || engine.memoryMiB < 16 || engine.threads == 1
         || !a.method.startsWith ( "LZMA2" ) )
        return 0;
    // Finish a short run in one wave when every block fits in the budget.
    // Leave room in the queue for sequential writes during longer runs.
    const int automatic = a.unpacked <= std::min ( engine.memoryMiB, 384 ) * qint64 ( MiB ) ? 24 : 16;
    const int limit = std::min ( QThread::idealThreadCount (), engine.threads > 0 ? std::min ( engine.threads, 32 ) : automatic );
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
    Mapping stream ( data, size_t ( a.size ) );
    Header header;
    auto& h = header.info;
    if ( SzArEx_Open ( &h, &stream, &alloc, &alloc ) != SZ_OK || h.db.NumFolders != 1
         || h.db.NumPackStreams != 1 || !h.NumFiles || h.NumFiles > a.entries.size ()
         || SzAr_GetFolderUnpackSize ( &h.db, 0 ) != UInt64 ( a.unpacked )
         || h.dataPos > stream.size || h.db.PackPositions[ 0 ] != 0 || h.db.PackPositions[ 1 ] > stream.size - h.dataPos )
        return 0;
    const Byte* desc = h.db.CodersData + h.db.FoCodersOffsets[ 0 ];
    const auto descSize = h.db.FoCodersOffsets[ 1 ] - h.db.FoCodersOffsets[ 0 ];
    CSzData coder{ desc, descSize };
    CSzFolder folder{};
    if ( SzGetNextFolderItem ( &folder, &coder ) != SZ_OK || coder.Size || folder.NumCoders != 1
         || folder.NumPackStreams != 1 || folder.Coders[ 0 ].MethodID != 0x21
         || folder.Coders[ 0 ].PropsSize != 1 || folder.Coders[ 0 ].PropsOffset >= descSize )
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
        if ( !e.folder && e.size && ( !SzBitWithVals_Check ( &h.CRCs, i )
             || e.crc.isEmpty () || e.crc.toUInt ( nullptr, 16 ) != h.CRCs.Vals[ i ] ) )
            return 0;
    }
    // The writer can retain 16 two-MiB batches for small files.
    const int reserve = write && a.files >= 16 && engine.memoryMiB >= 96 ? 32 : 0;
    const auto budget = size_t ( std::min ( engine.memoryMiB, 384 ) - reserve ) * MiB;
    // Match Lzma2Dec_GetOldProps. Retain all permitted distances.
    const size_t dict = prop == 40 ? UINT32_MAX : ( size_t ( 2 | ( prop & 1 ) ) << ( prop / 2 + 11 ) );
    // If even two streaming dictionaries cannot fit, parsing can
    // stop as soon as an independent block cannot fit twice either.
    const auto limitBytes = budget / 2 - 65536;
    const auto maxBlock = h.NumFiles == 1 && dict <= limitBytes ? std::numeric_limits<size_t>::max () : limitBytes;
    std::vector<Block> blocks;
    size_t copied = 0;
    if ( !plan ( data + h.dataPos, size_t ( h.db.PackPositions[ 1 ] ), size_t ( a.unpacked ),
                 blocks, engine, maxBlock, copied ) )
        return 0;
    size_t largest = 1;
    for ( const auto& b : blocks )
        largest = std::max ( largest, b.size );
    const int count = std::min ( { limit, int ( blocks.size () ), int ( budget / ( largest + 65536 ) ) } );
    const bool single = h.NumFiles == 1;
    if ( single && ( !write || writeAt ) && largest <= size_t ( std::numeric_limits<z_off_t>::max () )
         && !SzArEx_IsDir ( &h, 0 ) && SzBitWithVals_Check ( &h.CRCs, 0 )
         && h.UnpackPositions[ 0 ] == 0 && h.UnpackPositions[ 1 ] == UInt64 ( a.unpacked ) )
    {
        // Use at least one handoff interval for small dictionaries.
        size_t window = std::max ( 2 * MiB, dict );
        const int streams = std::min ( { limit, int ( blocks.size () ), int ( budget / ( window + 65536 ) ) } );
        if ( streams >= 2 && streams > count )
        {
            // If full dictionaries would leave most cores idle across
            // several waves of range decoding, use the threaded handler.
            // Stored chunks benefit from the direct mapped writes instead.
            if ( writeAt && !engine.threads && dict >= 64 * MiB && streams * 2 < limit && size_t ( streams ) < blocks.size ()
                 && copied < size_t ( a.unpacked ) / 2 )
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
                    return streamSingle ( a, engine, h, blocks, prop, window, writers, write, writeAt, prepare, view );
                }
            }
#endif
            if ( writeAt && size_t ( streams ) * ( 4 * MiB + 65536 ) <= budget )
                window = std::max ( window, 4 * MiB );
            return streamSingle ( a, engine, h, blocks, prop, window, streams, write, writeAt, prepare, 0 );
        }
    }
    if ( count < 2 )
        return 0;

    // Recycle bounded buffers. The consumer commits bytes in input order,
    // so a file may cross blocks and a block may span thousands of files.
    // Spare slots let busy workers start the following wave while the
    // consumer is still writing earlier blocks to disk.
    const auto capacity = std::min ( { size_t ( count * 2 ), blocks.size (), budget / ( largest + 65536 ) } );
    auto ring = std::make_unique<Slot[]> ( capacity );
    QThreadPool pool;
    pool.setMaxThreadCount ( count );
    auto launch = [ & ] ( size_t index )
    {
        auto& slot = ring[ index % capacity ];
        if ( !slot.data )
            slot.data = std::make_unique_for_overwrite<Byte[]> ( largest );
        pool.start ( [ &, index ]
        {
            auto& out = ring[ index % capacity ];
            const auto& b = blocks[ index ];
            const bool last = index + 1 == blocks.size ();
            size_t got = b.size, consumed = b.packed;
            ELzmaStatus status{};
            const auto rc = Lzma2Decode ( out.data.get (), &got, b.input, &consumed, prop,
                                           last ? LZMA_FINISH_END : LZMA_FINISH_ANY, &status, &alloc );
            out.ok = rc == SZ_OK && got == b.size && consumed == b.packed
                     && status == ( last ? LZMA_STATUS_FINISHED_WITH_MARK : LZMA_STATUS_NOT_FINISHED );
            if ( out.ok && single )
                out.crc = libdeflate_crc32 ( 0, out.data.get (), got );
            out.ready.release ();
        } );
    };
    for ( size_t i = 0; i < capacity; ++i )
        launch ( i );
    UInt32 fileIndex = 0;
    quint32 crc = 0, folderCrc = 0;
    size_t position = 0;
    for ( size_t index = 0; index < blocks.size (); ++index )
    {
        auto& slot = ring[ index % capacity ];
        while ( !slot.ready.tryAcquire ( 1, 40 ) )
            check ( engine );
        if ( !slot.ok )
            throw Error{ "LZMA2 数据块损坏。", a.path };
        if ( single )
        {
            crc = crc32_combine ( crc, slot.crc, z_off_t ( blocks[ index ].size ) );
            folderCrc = crc;
        }
        size_t offset = 0;
        while ( fileIndex < h.NumFiles )
        {
            check ( engine );
            const auto& e = a.entries.at ( fileIndex );
            const auto fileEnd = h.UnpackPositions[ fileIndex + 1 ];
            if ( offset == blocks[ index ].size && fileEnd > position )
                break;
            const auto n = std::min<size_t> ( { size_t ( fileEnd - position ), blocks[ index ].size - offset, MiB } );
            const Byte* src = slot.data.get () + offset;
            if ( n && !single )
            {
                const auto partial = libdeflate_crc32 ( 0, src, n );
                crc = crc32_combine ( crc, partial, z_off_t ( n ) );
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
} // namespace az::detail
