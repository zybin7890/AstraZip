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
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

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
    size_t packed, size;
};
void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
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
        size_t n = bytes - pos;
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
        check ( engine );
        const size_t stop = pos - ( end ? 0 : 1 );
        if ( stop > start )
        {
            if ( parser.decoder.dicPos <= produced || blocks.size () >= 65536 )
                return false;
            blocks.push_back ( { p + start, stop - start, parser.decoder.dicPos - produced } );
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
} // namespace

int decodeSevenBlocks ( const Archive& a, const Engine& engine, const SevenWrite& write )
{
    if ( !a.nativeSeven || a.format != "7z" || a.encrypted || engine.forceExternal
         || a.unpacked < 8 * qint64 ( MiB ) || a.size <= 32 || quint64 ( a.size ) > PTRDIFF_MAX
         || quint64 ( a.unpacked ) > PTRDIFF_MAX || engine.memoryMiB < 16 || engine.threads == 1
         || !a.method.startsWith ( "LZMA2" ) )
        return 0;
    const int limit = std::min ( QThread::idealThreadCount (), engine.threads > 0 ? std::min ( engine.threads, 32 ) : 16 );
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
    std::vector<Block> blocks;
    if ( !plan ( data + h.dataPos, size_t ( h.db.PackPositions[ 1 ] ), size_t ( a.unpacked ), blocks, engine ) )
        return 0;
    size_t largest = 1;
    for ( const auto& b : blocks )
        largest = std::max ( largest, b.size );
    // The writer can retain 16 two-MiB batches for small files.
    const int reserve = write && a.files >= 16 && engine.memoryMiB >= 96 ? 32 : 0;
    const auto budget = size_t ( std::min ( engine.memoryMiB, 384 ) - reserve ) * MiB;
    if ( largest > budget / 2 )
        return 0;
    const int count = std::min ( { limit, int ( blocks.size () ), int ( budget / ( largest + 65536 ) ) } );
    if ( count < 2 )
        return 0;

    // Recycle bounded buffers. The consumer commits bytes in input order,
    // so a file may cross blocks and a block may span thousands of files.
    // Spare slots let busy workers start the following wave while the
    // consumer is still writing earlier blocks to disk.
    const auto capacity = std::min ( { size_t ( count * 2 ), blocks.size (), budget / ( largest + 65536 ) } );
    const bool single = h.NumFiles == 1;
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
