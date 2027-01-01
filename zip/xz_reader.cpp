// Independent XZ LZMA2 blocks. Only the coordinator owns file handles and
// publishes progress. Workers decode bounded slices into private or mapped dictionaries.
#include "xz_reader.h"

#include "third_party/lzma/Alloc.h"
#include "third_party/lzma/Bra.h"
#include "third_party/lzma/Lzma2Dec.h"
#include "worker_cpu.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <libdeflate.h>
#include <QDir>
#include <QScopeGuard>
#include <QSemaphore>
#include <QtEndian>
#include <QThread>
#include <QThreadPool>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#if defined( _WIN64 ) && ( defined( _MSC_VER ) || ( defined( __MINGW64__ ) && defined( __x86_64__ ) ) )
#define AZ_XZ_MAPPED
#include <excpt.h>
#include <QStorageInfo>
#endif
#endif

namespace az::detail
{
namespace
{
constexpr quint64 MiB = 1 << 20;
constexpr size_t inputSize = MiB;
constexpr size_t step = 2 * MiB;

void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

[[noreturn]] void damaged ()
{
    throw Error{ "XZ 数据或校验值损坏。" };
}

quint64 crc64Update ( quint64 crc, const Byte* p, size_t n )
{
    // Reflected CRC64/XZ. Complement once after the final output slice.
    static constexpr auto tables = []
    {
        std::array<std::array<quint64, 256>, 8> t{};
        for ( unsigned i = 0; i < 256; ++i )
        {
            quint64 v = i;
            for ( auto& row : t )
            {
                for ( unsigned j = 0; j < 8; ++j )
                    v = ( v >> 1 ) ^ ( ( v & 1 ) ? 0xc96c5795d7870f42ULL : 0 );
                row[ i ] = v;
            }
        }
        return t;
    } ();
    while ( n >= 8 )
    {
        crc ^= qFromLittleEndian<quint64> ( p );
        crc = tables[ 7 ][ Byte ( crc ) ] ^ tables[ 6 ][ Byte ( crc >> 8 ) ]
            ^ tables[ 5 ][ Byte ( crc >> 16 ) ] ^ tables[ 4 ][ Byte ( crc >> 24 ) ]
            ^ tables[ 3 ][ Byte ( crc >> 32 ) ] ^ tables[ 2 ][ Byte ( crc >> 40 ) ]
            ^ tables[ 1 ][ Byte ( crc >> 48 ) ] ^ tables[ 0 ][ Byte ( crc >> 56 ) ];
        n -= 8;
        p += 8;
    }
    while ( n-- )
        crc = tables[ 0 ][ Byte ( crc ^ *p++ ) ] ^ ( crc >> 8 );
    return crc;
}

quint64 vli ( QByteArrayView& data )
{
    quint64 n = 0;
    for ( unsigned shift = 0; shift < 63; shift += 7 )
    {
        if ( data.isEmpty () )
            damaged ();
        const auto b = Byte ( data.front () );
        data = data.sliced ( 1 );
        if ( shift && !b )
            damaged (); // Non-minimal encoding.
        n |= quint64 ( b & 127 ) << shift;
        if ( b < 128 )
            return n;
    }
    damaged ();
}

void padding ( QByteArrayView bytes )
{
    for ( const auto b : bytes )
        if ( b )
            damaged ();
}

void verifyCrc ( QByteArrayView data, const char* expected )
{
    if ( libdeflate_crc32 ( 0, data.data (), size_t ( data.size () ) ) != qFromLittleEndian<quint32> ( expected ) )
        damaged ();
}

QByteArray readAt ( QFile& file, quint64 offset, quint64 length )
{
    if ( !file.seek ( qint64 ( offset ) ) )
        throw Error{ "无法定位 XZ 数据。", file.errorString () };
    auto data = file.read ( qint64 ( length ) );
    if ( quint64 ( data.size () ) != length )
        damaged ();
    return data;
}

struct Block
{
    quint64 input, packed, output, size;
    quint64 checksum = 0;
    quint32 x86Offset = 0;
    Byte prop = 0;
    bool x86 = false;
};

struct Plan
{
    std::vector<Block> blocks;
    quint64 window = 0, largest = 0;
    bool crc64 = false;

    bool parse ( QFile& file, const Archive& a, const Engine& engine, quint64 budget )
    {
        const quint64 length = quint64 ( a.size );
        if ( length < 32 || length % 4 )
            return false;
        const auto footer = readAt ( file, length - 12, 12 );
        if ( !footer.endsWith ( "YZ" ) ) // Includes optional stream padding.
            return false;
        verifyCrc ( QByteArrayView ( footer ).sliced ( 4, 6 ), footer.constData () );
        if ( footer[ 8 ] || ( footer[ 9 ] != 1 && footer[ 9 ] != 4 ) )
            return false;
        crc64 = footer[ 9 ] == 4;
        const quint64 checkSize = crc64 ? 8 : 4;
        const quint64 indexSize = ( 1 + quint64 ( qFromLittleEndian<quint32> ( footer.constData () + 4 ) ) ) * 4;
        if ( indexSize < 8 || indexSize > length - 24 )
            damaged ();
        if ( indexSize > budget / 16 )
            return false;
        const quint64 indexPos = length - 12 - indexSize;
        const auto index = readAt ( file, indexPos, indexSize );
        QByteArrayView records = QByteArrayView ( index ).first ( index.size () - 4 );
        verifyCrc ( records, index.constData () + records.size () );
        if ( records.front () )
            damaged ();
        records = records.sliced ( 1 );
        const quint64 count = vli ( records );
        if ( count < 2 || count > budget / 8 / sizeof ( Block ) )
            return false;
        if ( count > quint64 ( records.size () ) / 2 )
            damaged ();
        blocks.reserve ( size_t ( count ) );
        quint64 in = 12, out = 0;
        for ( quint64 i = 0; i < count; ++i )
        {
            if ( !( i % 1024 ) )
                check ( engine );
            const quint64 unpadded = vli ( records );
            const quint64 raw = vli ( records );
            if ( unpadded <= 12 + checkSize || unpadded > indexPos - in || raw > quint64 ( INT64_MAX ) - out )
                damaged ();
            if ( !raw )
                return false;
            blocks.push_back ( { in, unpadded, out, raw } );
            in += ( unpadded + 3 ) & ~quint64 ( 3 );
            out += raw;
        }
        if ( records.size () > 3 )
            damaged ();
        padding ( records );
        // A concatenation's final index covers only its last stream.
        if ( in != indexPos )
            return false;
        if ( out != quint64 ( a.unpacked ) || out != quint64 ( a.entries.first ().size ) )
            damaged ();
        const auto header = readAt ( file, 0, 12 );
        if ( !header.startsWith ( QByteArrayView ( "\xfd" "7zXZ\0", 6 ) ) )
            return false;
        verifyCrc ( QByteArrayView ( header ).sliced ( 6, 2 ), header.constData () + 8 );
        if ( header[ 6 ] != footer[ 8 ] || header[ 7 ] != footer[ 9 ] )
            damaged ();

        const quint64 cap = quint64 ( std::clamp ( engine.maxDictionaryGiB, 1, 64 ) ) << 30;
        for ( auto& b : blocks )
        {
            check ( engine );
            const auto h = readAt ( file, b.input, std::min<quint64> ( b.packed - checkSize - 1, 1024 ) );
            const qsizetype hs = ( Byte ( h[ 0 ] ) + 1 ) * 4;
            if ( hs < 12 || hs > h.size () )
                damaged ();
            verifyCrc ( QByteArrayView ( h ).first ( hs - 4 ), h.constData () + hs - 4 );
            const Byte flags = Byte ( h[ 1 ] );
            if ( flags & 0x3e )
                return false; // Three or more filters, or reserved flags.
            QByteArrayView spec = QByteArrayView ( h ).sliced ( 2, hs - 6 );
            const auto pad = ( 4 - b.packed % 4 ) % 4;
            b.input += quint64 ( hs );
            b.packed -= quint64 ( hs ) + checkSize;
            if ( ( flags & 0x40 ) && vli ( spec ) != b.packed )
                damaged ();
            if ( ( flags & 0x80 ) && vli ( spec ) != b.size )
                damaged ();
            if ( flags & 1 )
            {
                if ( vli ( spec ) != 0x04 ) // x86 BCJ followed by LZMA2.
                    return false;
                const auto props = vli ( spec );
                if ( props != 0 && props != 4 )
                    return false;
                b.x86 = true;
                if ( props )
                {
                    if ( spec.size () < 4 )
                        damaged ();
                    b.x86Offset = qFromLittleEndian<quint32> ( spec.data () );
                    spec = spec.sliced ( 4 );
                }
            }
            if ( vli ( spec ) != 0x21 )
                return false;
            if ( vli ( spec ) != 1 || spec.isEmpty () )
                damaged ();
            b.prop = Byte ( spec.front () );
            if ( b.prop > 40 )
                damaged ();
            padding ( spec.sliced ( 1 ) );
            const quint64 dict = b.prop == 40 ? UINT32_MAX
                : quint64 ( 2 + ( b.prop & 1 ) ) << ( b.prop / 2 + 11 );
            if ( dict > cap )
                throw Error{ "XZ 解压字典超过设置上限。", a.path };
            largest = std::max ( largest, b.size );
            // Keep BCJ blocks intact until LZMA2 has finished using the history.
            window = std::max ( window, b.x86 ? b.size : std::min ( dict, b.size ) );
            const auto tail = readAt ( file, b.input + b.packed, pad + checkSize );
            padding ( QByteArrayView ( tail ).first ( qsizetype ( pad ) ) );
            const auto* value = tail.constData () + pad;
            b.checksum = crc64 ? qFromLittleEndian<quint64> ( value ) : qFromLittleEndian<quint32> ( value );
        }
        return true;
    }
};

#ifdef AZ_XZ_MAPPED
int mappedWorkers ( const QString& stage, const Engine& engine, quint64 largest, int limit, int count )
{
    if ( !engine.preallocate || engine.threads || engine.memoryMiB != 384
         || largest < 32 * MiB || largest > 512 * MiB || stage.startsWith ( "//" ) )
        return 0;
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof ( status );
    if ( !GlobalMemoryStatusEx ( &status ) )
        return 0;
    // Bound whole output views separately from private dictionaries. Charge
    // for the input slice, decoder state and mapping alignment as well.
    const auto headroom = std::min ( status.ullAvailPhys, status.ullAvailPageFile );
    // Wider blocks need more than the normal 2 GiB view budget to run
    // together. These are slices of the output file, not private copies.
    const auto budget = largest >= 128 * MiB ? std::min<quint64> ( 6144 * MiB, headroom / 3 )
                                              : std::min<quint64> ( 2048 * MiB, headroom / 8 );
    const int workers = std::min ( limit, int ( budget / ( largest + inputSize + 256 * 1024 ) ) );
    // With equally many workers, mapping still avoids feeding each
    // dictionary slice through a single writer on the caller's thread.
    if ( workers < 2 || workers < count )
        return 0;
    const QStorageInfo volume ( stage );
    if ( volume.fileSystemType () != "NTFS"
         || GetDriveTypeW ( qUtf16Printable ( QDir::toNativeSeparators ( volume.rootPath () ) ) ) != DRIVE_FIXED )
        return 0;
    return workers;
}

bool prepareViews ( QFile& output, qint64 size, quint64 largest )
{
    const auto attrs = GetFileAttributesW ( qUtf16Printable ( QDir::toNativeSeparators ( output.fileName () ) ) );
    if ( attrs == INVALID_FILE_ATTRIBUTES
         || ( attrs & ( FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_REPARSE_POINT
                        | FILE_ATTRIBUTE_SPARSE_FILE ) ) )
        return false;
    // Probe before starting any worker. A refusal leaves the same NewOnly
    // staging file available to the private-buffer writer.
    auto* probe = output.resize ( size ) ? output.map ( 0, qint64 ( largest ) ) : nullptr;
    if ( !probe )
    {
        output.unsetError ();
        return false;
    }
    if ( !output.unmap ( probe ) )
        throw Error{ "无法释放 XZ 文件映射。", output.errorString () };
    return true;
}
#endif

struct Worker
{
    CLzma2Dec state{};
    const Block* block = nullptr;
    std::unique_ptr<Byte[]> history, input;
    quint64 consumed = 0, produced = 0, crc = 0;
    size_t first = 0, last = 0, start = 0, size = 0;
    bool complete = false, failed = false, ioError = false;

    ~Worker ()
    {
        Lzma2Dec_FreeProbs ( &state, &g_Alloc );
    }

    void reset ( const Block& b, const Plan& plan, QFile* mapped )
    {
        block = &b;
        consumed = produced = 0;
        first = last = size = 0;
        complete = failed = ioError = false;
        crc = plan.crc64 ? ~quint64{} : 0;
        if ( !input )
        {
            if ( !mapped )
                history = std::make_unique_for_overwrite<Byte[]> ( size_t ( plan.window ) );
            input = std::make_unique_for_overwrite<Byte[]> ( inputSize );
        }
        if ( Lzma2Dec_AllocateProbs ( &state, b.prop, &g_Alloc ) != SZ_OK )
            throw Error{ "无法分配 XZ 解码器。" };
        state.decoder.dic = mapped ? mapped->map ( qint64 ( b.output ), qint64 ( b.size ) ) : history.get ();
        if ( !state.decoder.dic )
            throw Error{ "无法映射 XZ 暂存文件。" };
        state.decoder.dicBufSize = size_t ( mapped ? b.size : plan.window );
        Lzma2Dec_Init ( &state );
    }

    bool unmap ( QFile& output )
    {
        if ( state.decoder.dic && !output.unmap ( state.decoder.dic ) )
            return false;
        state.decoder.dic = nullptr;
        return true;
    }

    void prepare ( QFile& file )
    {
        if ( first == last )
        {
            first = 0;
            last = size_t ( std::min<quint64> ( inputSize, block->packed - consumed ) );
            if ( !last || !file.seek ( qint64 ( block->input + consumed ) )
                 || file.read ( reinterpret_cast<char*> ( input.get () ), qint64 ( last ) ) != qint64 ( last ) )
                damaged ();
        }
    }

#if defined( __MINGW64__ ) && defined( __x86_64__ )
    __attribute__ ( ( noinline, noclone ) )
#endif
    void decode ( bool crc64 ) noexcept
    {
        auto& dic = state.decoder;
        // The final marker may be in the next input buffer. Only a private
        // ring can wrap. A mapped block must preserve its first byte.
        if ( history && !block->x86 && dic.dicPos == dic.dicBufSize )
            dic.dicPos = 0;
        start = dic.dicPos;
        const auto room = std::min<size_t> ( step, dic.dicBufSize - start );
        const auto wanted = size_t ( std::min<quint64> ( room, block->size - produced ) );
        const auto mode = wanted == block->size - produced ? LZMA_FINISH_END : LZMA_FINISH_ANY;
        size_t used = last - first;
        ELzmaStatus status{};
        const auto rc = Lzma2Dec_DecodeToDic ( &state, start + wanted, input.get () + first, &used, mode, &status );
        failed = rc != SZ_OK || used > last - first || dic.dicPos < start || dic.dicPos > start + wanted;
        if ( failed )
            return;
        first += used;
        consumed += used;
        size = dic.dicPos - start;
        produced += size;
        complete = status == LZMA_STATUS_FINISHED_WITH_MARK;
        failed = complete ? consumed != block->packed || produced != block->size
                          : ( !used && !size ) || consumed == block->packed;
        if ( failed )
            return;
        if ( block->x86 )
        {
            if ( !complete )
            {
                size = 0; // Never publish the intermediate LZMA2 output.
                return;
            }
            // Convert once per XZ block, including instructions spanning slices.
            // Incomplete instructions at EOF stay unchanged and are part of the CRC.
            start = 0;
            size = size_t ( produced );
            UInt32 stateX86 = Z7_BRANCH_CONV_ST_X86_STATE_INIT_VAL;
            z7_BranchConvSt_X86_Dec ( dic.dic, size, block->x86Offset, &stateX86 );
        }
        crc = crc64 ? crc64Update ( crc, dic.dic + start, size )
                    : libdeflate_crc32 ( quint32 ( crc ), dic.dic + start, size );
        if ( complete )
            failed = ( crc64 ? ~crc : crc ) != block->checksum;
    }
};

#ifdef AZ_XZ_MAPPED
// Keep all ownership outside SEH. Catch paging I/O errors only, including
// any raised during the final BCJ conversion and the checksum pass.
#if defined( __MINGW64__ ) && defined( __x86_64__ )
extern "C" LONG azXzIoFilter ( EXCEPTION_POINTERS* info, void* )
{
    return info->ExceptionRecord->ExceptionCode == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER
                                                                           : EXCEPTION_CONTINUE_SEARCH;
}
__attribute__ ( ( noinline, noclone ) )
#endif
void decodeMapped ( Worker& w, bool crc64 )
{
#if defined( __MINGW64__ ) && defined( __x86_64__ )
    volatile bool finished = false;
    __try1 ( azXzIoFilter ) w.decode ( crc64 );
    finished = true;
    __except1 w.ioError = !finished;
#else
    __try
    {
        w.decode ( crc64 );
    }
    __except ( GetExceptionCode () == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH )
    {
        w.ioError = true;
    }
#endif
}
#endif
} // namespace

int decodeXzBlocks ( const Archive& a, const Engine& engine, const QString& stage )
{
    if ( engine.forceExternal || a.format != "xz" || a.volumes != 1 || a.encrypted || a.entries.size () != 1
         || a.size < 32 || a.unpacked <= 0 || !a.inner.isEmpty () || a.cache || !a.tarData.isNull () )
        return 0;
    const auto& entry = a.entries.first ();
    if ( entry.folder || entry.link || entry.synthetic || entry.encrypted || entry.size < 0 || !validPath ( entry.path )
         || entry.path.contains ( '/' ) || entry.path.contains ( '\\' ) )
        return 0;
    check ( engine );
    const QFileInfo source ( a.path );
    auto name = source.completeBaseName ();
    if ( source.suffix ().compare ( "txz", Qt::CaseInsensitive ) == 0 )
        name += ".tar";
    if ( entry.path != name )
        return 0;
    QFile file ( a.path );
    if ( !file.open ( QFile::ReadOnly | QFile::Unbuffered ) || file.size () != a.size )
        throw Error{ "无法读取 XZ 文件或文件已更改。", a.path };
    const quint64 budget = quint64 ( std::clamp ( engine.memoryMiB, 0, stage.isEmpty () ? 3072 : 384 ) ) * MiB;
    Plan plan;
    if ( !plan.parse ( file, a, engine, budget ) )
        return 0;
    int limit = engine.threads;
    if ( limit <= 0 )
    {
        limit = QThread::idealThreadCount ();
#ifdef Q_OS_WIN
        DWORD_PTR mask{}, system{};
        if ( GetProcessAffinityMask ( GetCurrentProcess (), &mask, &system ) )
            limit = std::min ( limit, std::popcount ( mask ) );
#endif
    }
    // Budget a full BCJ block or rolling history for plain LZMA2.
    // A larger slice avoids dispatching one task per tiny dictionary wrap.
    plan.window = std::min ( plan.largest, std::max ( plan.window, step * quint64 ( 2 ) ) );
    const quint64 metadata = plan.blocks.capacity () * sizeof ( Block );
    if ( metadata >= budget )
        return 0;
    const quint64 perWorker = plan.window + inputSize + 128 * 1024;
    limit = std::min ( { 24, limit, int ( plan.blocks.size () ) } );
    int count = std::min ( { 16, limit, int ( ( budget - metadata ) / perWorker ) } );
    int candidate = 0;
#ifdef AZ_XZ_MAPPED
    if ( !stage.isEmpty () && quint64 ( entry.size ) > budget )
        candidate = mappedWorkers ( stage, engine, plan.largest, limit, count );
#endif
    if ( count < 2 && candidate < 2 )
        return 0;

    QFile output;
    QFile* mapped = nullptr;
    if ( !stage.isEmpty () )
    {
        output.setFileName ( QDir ( stage ).filePath ( entry.path ) );
#ifdef AZ_XZ_MAPPED
        const bool opened = candidate && output.open ( QFile::ReadWrite | QFile::NewOnly | QFile::Unbuffered );
        if ( !opened && count < 2 )
            return 0;
#endif
        if ( !output.isOpen () && !output.open ( QFile::WriteOnly | QFile::NewOnly | QFile::Unbuffered ) )
            throw Error{ "无法创建 XZ 暂存文件。", output.errorString () };
#ifdef Q_OS_WIN
        if ( engine.preallocate )
            reserveOutput ( output, entry.size );
#endif
#ifdef AZ_XZ_MAPPED
        if ( opened && prepareViews ( output, entry.size, plan.largest ) )
        {
            mapped = &output;
            count = candidate;
        }
        else if ( count < 2 )
        {
            // A BCJ block can exceed the private buffer budget. Only the
            // empty NewOnly probe in our private stage needs to be undone.
            if ( !output.remove () )
                throw Error{ "无法清理 XZ 暂存文件。", output.errorString () };
            return 0;
        }
#endif
    }

    auto workers = std::make_unique<Worker[]> ( count );
    std::atomic<quint32> ready{ 0 };
    QSemaphore wake;
    QThreadPool pool;
    pool.setMaxThreadCount ( count );
    const auto drain = qScopeGuard ( [ & ]
    {
        pool.waitForDone ();
        if ( mapped )
            for ( int i = 0; i < count; ++i )
                workers[ i ].unmap ( output );
    } );
    auto launch = [ & ] ( int i )
    {
        workers[ i ].prepare ( file );
        pool.start (
            [ &, i ]
            {
                thread_local const WorkerPreference preference;
#ifdef AZ_XZ_MAPPED
                if ( mapped )
                    decodeMapped ( workers[ i ], plan.crc64 );
                else
#endif
                    workers[ i ].decode ( plan.crc64 );
                if ( !ready.fetch_or ( quint32 ( 1 ) << i ) )
                    wake.release ();
            }
        );
    };
    size_t next = 0;
    for ( int i = 0; i < count; ++i )
    {
        workers[ i ].reset ( plan.blocks[ next++ ], plan, mapped );
        launch ( i );
    }
    size_t finished = 0;
    quint64 total = 0;
    int shown = -1;
    while ( finished < plan.blocks.size () )
    {
        while ( !wake.tryAcquire ( 1, 35 ) )
            check ( engine );
        const auto mask = ready.exchange ( 0 );
        for ( int i = 0; i < count; ++i )
        {
            if ( !( mask & ( quint32 ( 1 ) << i ) ) )
                continue;
            check ( engine );
            auto& w = workers[ i ];
            if ( w.ioError )
                throw Error{ "解压 XZ 时发生磁盘读写错误。", a.path };
            if ( w.failed )
                damaged ();
            if ( !mapped && output.isOpen () && w.size )
            {
                const auto offset = qint64 ( w.block->output + w.produced - w.size );
                if ( !output.seek ( offset )
                     || output.write ( reinterpret_cast<const char*> ( w.history.get () + w.start ), qint64 ( w.size ) )
                            != qint64 ( w.size ) )
                    throw Error{ "写入 XZ 暂存文件失败。", output.errorString () };
            }
            total += w.size;
            if ( w.complete )
            {
                if ( mapped && !w.unmap ( output ) )
                    throw Error{ "无法完成 XZ 映射写入。", output.errorString () };
                ++finished;
                if ( next == plan.blocks.size () )
                    continue;
                w.reset ( plan.blocks[ next++ ], plan, mapped );
            }
            launch ( i );
        }
        if ( engine.progress )
        {
            const int percent = int ( 100.0 * double ( total ) / double ( a.unpacked ) );
            if ( percent != shown )
            {
                shown = percent;
                engine.progress ( percent, output.isOpen () ? "正在并行解压 XZ" : "正在并行校验 XZ" );
            }
        }
    }
    check ( engine );
    if ( total != quint64 ( a.unpacked ) )
        damaged ();
    if ( output.isOpen () )
    {
        if ( !output.flush () || output.size () != entry.size )
            throw Error{ "写入 XZ 暂存文件失败。", output.errorString () };
        if ( entry.modifiedMs && !output.setFileTime (
                QDateTime::fromMSecsSinceEpoch ( entry.modifiedMs ), QFileDevice::FileModificationTime ) )
            throw Error{ "无法设置 XZ 解压文件时间。", entry.path };
    }
    return int ( finished );
}
} // namespace az::detail
