// One standard XZ stream. Each indexed block has an independent LZMA2 dictionary.
#include "xz_writer.h"

#include "third_party/lzma/Alloc.h"
#include "third_party/lzma/Bra.h"
#include "lzma_tune.h"
#include "worker_cpu.h"
#include "zip_writer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <exception>
#include <libdeflate.h>
#include <mutex>
#include <QProcess>
#include <QScopeGuard>
#include <QSemaphore>
#include <QtEndian>
#include <QThread>
#include <QThreadPool>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace az::detail
{
namespace
{
constexpr qint64 MiB = 1 << 20;
constexpr qint64 normalBudget = 6144 * MiB;

qint64 encodedLimit ( qint64 bytes )
{
    return bytes + bytes / 32 + 65536;
}

void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

template<typename T>
void appendLe ( QByteArray& bytes, T value )
{
    value = qToLittleEndian ( value );
    bytes.append ( reinterpret_cast<const char*> ( &value ), sizeof ( value ) );
}

void appendVli ( QByteArray& bytes, quint64 n )
{
    while ( n >= 128 )
    {
        bytes.append ( char ( 0x80 | ( n & 127 ) ) );
        n >>= 7;
    }
    bytes.append ( char ( n ) );
}

void pad ( QByteArray& bytes )
{
    while ( bytes.size () % 4 )
        bytes.append ( '\0' );
}

void appendCrc ( QByteArray& bytes )
{
    appendLe ( bytes, quint32 ( libdeflate_crc32 ( 0, bytes.constData (), size_t ( bytes.size () ) ) ) );
}

void write ( QFile& file, const QByteArray& bytes )
{
    if ( file.write ( bytes ) != bytes.size () )
        throw Error{ "无法写入 XZ 数据。", file.errorString () };
}

struct XzProgress : ICompressProgress
{
    std::atomic_bool stop{ false };
    XzProgress ()
    {
        ICompressProgress::Progress = [] ( ICompressProgressPtr p, UInt64, UInt64 ) -> SRes
        { return static_cast<const XzProgress*> ( p )->stop.load () ? SZ_ERROR_PROGRESS : SZ_OK; };
    }
};

// A small TAR of source files usually has many short references and
// relatively little positional structure. Ignore NUL header padding.
bool textTar ( QByteArrayView data )
{
    if ( data.size () < 4 * MiB || data.sliced ( 257, 5 ) != "ustar" )
        return false;
    int total = 0, text = 0;
    for ( qsizetype i = 1; i < data.size (); i += 223 )
    {
        const auto ch = static_cast<uchar> ( data[ i ] );
        total += ch != 0;
        text += ( ch >= 32 && ch <= 126 ) || ch == '\t' || ch == '\n' || ch == '\r';
    }
    return total >= 4096 && text * 10 >= total * 9;
}

// On a two-core host a pair of independent LZMA2 encoders can outrun
// one encoder with a dedicated match finder. Restrict that choice to
// executable data. Filter selection still depends on each block's bytes.
bool startsWithX86Code ( const QString& path )
{
    QFile file ( path );
    if ( !file.open ( QIODevice::ReadOnly ) )
        return false;
    const auto data = file.read ( 4096 );
    QByteArrayView header ( data );
    if ( header.size () >= 512 && header.sliced ( 257, 5 ) == "ustar" )
        header = header.sliced ( 512 );
    if ( header.size () < 64 )
        return false;
    if ( header.startsWith ( "\x7f" "ELF" ) && header[ 5 ] == 1 )
    {
        const auto machine = qFromLittleEndian<quint16> ( header.data () + 18 );
        return machine == 3 || machine == 62;
    }
    if ( !header.startsWith ( "MZ" ) )
        return false;
    const auto offset = qFromLittleEndian<quint32> ( header.data () + 60 );
    if ( offset > header.size () - 6 || header.sliced ( offset, 4 ) != QByteArrayView ( "PE\0\0", 4 ) )
        return false;
    const auto machine = qFromLittleEndian<quint16> ( header.data () + offset + 4 );
    return machine == 0x14c || machine == 0x8664;
}

// Look for near calls and jumps that repeatedly resolve to the same
// address. Counting opcode bytes alone mistakes random input for code.
bool hasX86Branches ( QByteArrayView data )
{
    if ( data.size () < 4 * MiB )
        return false;
    constexpr int samples = 16, span = 8192;
    std::array<quint32, 1024> targets{};
    int calls = 0, repeated = 0;
    const auto* bytes = reinterpret_cast<const uchar*> ( data.data () );
    for ( int s = 0; s < samples; ++s )
    {
        const auto base = qsizetype ( quint64 ( data.size () ) * s / samples );
        for ( auto i = base; i + 4 < base + span; ++i )
        {
            if ( ( bytes[ i ] & 0xfe ) != 0xe8 || ( bytes[ i + 4 ] != 0 && bytes[ i + 4 ] != 255 ) )
                continue;
            const quint32 target = quint32 ( i + 5 ) + qFromLittleEndian<quint32> ( bytes + i + 1 );
            auto& entry = targets[ ( target * 2654435761u ) >> 22 ];
            ++calls;
            repeated += target && entry == target;
            entry = target;
            if ( calls >= 96 && repeated >= 8 )
                return true;
        }
    }
    return false;
}

struct Block
{
    QByteArray input, encoded;
    QSemaphore done;
    std::exception_ptr error;
    quint32 crc = 0;
    Byte prop = 0;
    bool x86 = false;

    void encode ( CLzma2EncHandle& encoder, CLzma2EncProps props, const XzProgress& progress, bool automatic, bool single )
    {
        const WorkerPreference preference;
        // The XZ check is over the original bytes, before the optional
        // branch conversion. Each block starts at its own address zero.
        crc = libdeflate_crc32 ( 0, input.constData (), size_t ( input.size () ) );
        x86 = automatic && hasX86Branches ( input );
        if ( x86 )
        {
            UInt32 state = Z7_BRANCH_CONV_ST_X86_STATE_INIT_VAL;
            z7_BranchConvSt_X86_Enc ( reinterpret_cast<Byte*> ( input.data () ), size_t ( input.size () ), 0, &state );
        }
        else if ( automatic && single && props.lzmaProps.level == 5 && textTar ( input ) )
        {
            props.lzmaProps.btMode = 1;
            props.lzmaProps.numHashBytes = 4;
            props.lzmaProps.lc = 4;
            props.lzmaProps.pb = 0;
            props.lzmaProps.fb = 128;
            props.lzmaProps.mc = 12;
        }
        props.lzmaProps.reduceSize = UInt64 ( input.size () );
        props.numBlockThreads_Max = 1;
        props.blockSize = LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID;
        Lzma2EncProps_Normalize ( &props );
        if ( !encoder )
            encoder = Lzma2Enc_Create ( &g_Alloc, &g_Alloc );
        if ( !encoder )
            throw Error{ "无法分配 XZ 编码器。" };
        if ( Lzma2Enc_SetProps ( encoder, &props ) != SZ_OK )
            throw Error{ "XZ 编码参数无效。" };
        Lzma2Enc_SetDataSize ( encoder, UInt64 ( input.size () ) );
        prop = Lzma2Enc_WriteProperties ( encoder );
        encoded.resize ( encodedLimit ( input.size () ) );
        size_t size = size_t ( encoded.size () );
        const auto rc = Lzma2Enc_Encode2 (
            encoder, nullptr, reinterpret_cast<Byte*> ( encoded.data () ), &size,
            nullptr, reinterpret_cast<const Byte*> ( input.constData () ), size_t ( input.size () ), &progress
        );
        if ( rc != SZ_OK )
            throw Error{ "XZ 压缩失败。", QString::number ( rc ) };
        encoded.resize ( qsizetype ( size ) );
    }

    void flush ( QFile& output, QByteArray& records, bool single )
    {
        // On multi-block streams both lengths let compatible readers schedule
        // independent decoding. Single blocks use the compact standard header.
        QByteArray header ( 2, '\0' );
        if ( !single )
        {
            header[ 1 ] = char ( 0xc0 );
            appendVli ( header, quint64 ( encoded.size () ) );
            appendVli ( header, quint64 ( input.size () ) );
        }
        if ( x86 )
        {
            header[ 1 ] = char ( Byte ( header[ 1 ] ) | 1 );
            header.append ( "\x04\x00", 2 );
        }
        header.append ( "\x21\x01", 2 ).append ( char ( prop ) );
        pad ( header );
        header[ 0 ] = char ( header.size () / 4 );
        appendCrc ( header );
        appendVli ( records, quint64 ( header.size () + encoded.size () + 4 ) );
        appendVli ( records, quint64 ( input.size () ) );
        write ( output, header );
        pad ( encoded );
        appendLe ( encoded, crc );
        write ( output, encoded );
    }
};

// Reserve space for both buffers, the match finder, and the SDK's worker overhead.
qint64 encoderBudget ( bool& pipeline )
{
    qint64 available = 0;
#ifdef Q_OS_WIN
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof ( status );
    if ( GlobalMemoryStatusEx ( &status ) )
    {
        const auto physical = pipeline ? status.ullAvailPhys * 2 / 3 : status.ullAvailPhys / 2;
        return std::min<qint64> ( pipeline ? 2 * normalBudget : normalBudget,
                                  qint64 ( std::min ( physical, status.ullAvailPageFile * 3 / 4 ) ) );
    }
#else
#ifdef Q_OS_LINUX
    available = linuxEncoderHeadroom ();
    if ( available < 0 )
#endif
    {
        // Without verified cgroup headroom keep the original count and queue.
        pipeline = false;
        const long pages = sysconf ( _SC_AVPHYS_PAGES );
        const long page = sysconf ( _SC_PAGESIZE );
        if ( pages > 0 && page > 0 )
            available = qint64 ( pages ) * page;
    }
#endif
    return std::min<qint64> ( pipeline ? 2 * normalBudget : normalBudget, available / 2 );
}

void startTar ( QProcess& tar, QStringList args, const Engine& engine )
{
    const QString exe = Engine::executable ();
    if ( exe.isEmpty () )
        throw Error{ "找不到 7-Zip 编解码器。" };
    args.removeFirst ();
    args = QStringList{ "a", "-so", "-bso0", "-bse2", "-bsp0", "-sccUTF-8", "-scsUTF-8", "-spd", "-ssc" } + args;
#ifdef Q_OS_WIN
    if ( engine.sharedSources )
        args.insert ( 1, "-ssw" );
    tar.setCreateProcessArgumentsModifier (
        [] ( QProcess::CreateProcessArguments* params )
        {
            params->flags |= CREATE_NO_WINDOW;
            if ( GetPriorityClass ( GetCurrentProcess () ) == BELOW_NORMAL_PRIORITY_CLASS )
                params->flags |= BELOW_NORMAL_PRIORITY_CLASS;
        }
    );
#else
    Q_UNUSED ( engine )
#endif
    tar.start ( exe, args, QIODevice::ReadOnly );
    if ( !tar.waitForStarted () )
        throw Error{ "无法启动 TAR 编码器。", tar.errorString () };
}

} // namespace

bool writeFastXz (
    const QString& destination, const QStringList& inputs, qint64 size, QStringList tarArgs,
    const Pack& settings, const Engine& engine
)
{
    if ( engine.forceExternal || !settings.method.isEmpty () || size < 0 || inputs.isEmpty () )
        return false;
    const auto& source = inputs.constFirst ();
    const bool wrapped = !tarArgs.isEmpty ();
#ifdef Q_OS_WIN
    // Preserve the explicit "do not read open files" policy of the external codec.
    if ( !wrapped && !engine.sharedSources )
        return false;
#endif
    int cores = std::max ( 1, QThread::idealThreadCount () );
#ifdef Q_OS_WIN
    DWORD_PTR mask{}, system{};
    if ( GetProcessAffinityMask ( GetCurrentProcess (), &mask, &system ) )
        cores = std::min ( cores, std::popcount ( mask ) );
#endif
    const int requested = settings.threads > 0 ? settings.threads : ( settings.independentThreads ? 0 : engine.threads );
    const int threads = std::clamp ( requested > 0 ? requested : cores, 1, 24 );
    const int level = std::max ( 1, settings.level );
    CLzma2EncProps defaults;
    Lzma2EncProps_Init ( &defaults );
    defaults.lzmaProps.level = level;
    const bool largeAuto = !wrapped && !requested && size >= 128 * MiB;
    bool pipeline = largeAuto && inputs.size () == 1 && !engine.threads && size >= 1024 * MiB && threads >= 4
                 && engine.memoryMiB == 384 && sizeof ( void* ) >= 8;
    const qint64 budget = encoderBudget ( pipeline );
    const bool mixedPair = threads >= 2 && level == 5 && engine.memoryMiB >= 256 && budget >= 512 * MiB;
    auto tuned = largeAuto && ( threads >= 4 || mixedPair )
               ? tuneXzBlocks ( source, size, level, std::min ( 8, threads / 2 ), defaults ) : 0;
    if ( level > 5 && !tuned )
        return false;
    const bool splitCode = largeAuto && !tuned && mixedPair && threads < 4 && budget >= 928 * MiB
                        && startsWithX86Code ( source );
    if ( splitCode )
    {
        tuned = 48 * MiB;
        auto& lz = defaults.lzmaProps;
        lz.dictSize = 24 * MiB;
        lz.btMode = 1;
        lz.numHashBytes = 4;
        lz.mc = 8;
        lz.fb = 64;
        lz.pb = 3;
        lz.lc = 4;
    }
    const bool structured = pipeline && defaults.planCopy && defaults.lzmaProps.btMode != 0;
    const bool standard = structured && level == 5 && tuned == 64 * MiB
                       && defaults.lzmaProps.dictSize == 64 * MiB;
    if ( standard && size >= 2048 * MiB && threads >= 8 && budget >= 8192 * MiB )
    {
        tuned = 128 * MiB;
        defaults.lzmaProps.mc = 6;
    }
    // Use the same long history as the large structured 7z profile.
    const bool wide = structured && level == 9 && size >= 2048 * MiB && threads >= 8 && tuned == 128 * MiB
                    && budget >= 8192 * MiB && engine.maxDictionaryGiB >= 2;
    if ( wide )
    {
        tuned = 256 * MiB;
        auto& lz = defaults.lzmaProps;
        lz.dictSize = 152 * MiB;
        lz.fb = 96;
        lz.mc = 8;
    }
    const int perBlock = !splitCode && level >= 5 && threads >= 2 && defaults.lzmaProps.btMode != 0 ? 2 : 1;
    // A single worker gains nothing by resetting its dictionary. Preserve
    // one continuous stream for that case, delegating very large inputs.
    const qint64 target = tuned ? tuned : level < 5 && threads > 1 ? 16 * MiB : 64 * MiB;
    defaults.lzmaProps.numThreads = defaults.numTotalThreads = perBlock;
    const auto cost = [ & ] ( qint64 bytes )
    {
        // The SDK consumes the source span directly. For these large BT4
        // jobs count both tree links and the rounded hash array.
        if ( wide || standard )
            return 8 * qint64 ( defaults.lzmaProps.dictSize ) + std::bit_ceil ( defaults.lzmaProps.dictSize )
                   + bytes + encodedLimit ( bytes ) + 32 * MiB;
        auto props = defaults.lzmaProps;
        props.reduceSize = UInt64 ( bytes );
        return 12 * qint64 ( LzmaEncProps_GetDictSize ( &props ) ) + 3 * bytes + 32 * MiB;
    };
    if ( wide )
    {
        // A larger dictionary is worthwhile only if we can keep the same
        // parallelism (up to five BT4 jobs) and one spare output slot.
        const qint64 spare = tuned + encodedLimit ( tuned ) + MiB;
        const auto workers = std::min<qint64> ( { 5, threads / perBlock, ( budget - spare ) / cost ( tuned ) } );
        defaults.lzmaProps.dictSize = 192 * MiB;
        if ( workers * cost ( tuned ) + spare > budget )
            defaults.lzmaProps.dictSize = 152 * MiB;
    }
    // The file sizes exclude TAR headers and padding. Thousands of short
    // members can push the stream past size + 1 MiB and reset the dictionary.
    // Materialize only a TAR that fits one ordinary XZ block. Release the
    // reader pool before starting the encoder and move its buffer into slot 0.
    QByteArray tarBlock;
    const qint64 limit = std::min<qint64> ( target, qint64 ( engine.memoryMiB ) * MiB / 4 );
    if ( wrapped && size < limit && cost ( limit ) <= budget )
        tarBlock = readTarBlock ( inputs, settings, engine, size, limit );
    const bool singleTar = !tarBlock.isEmpty ();
    const qint64 chunk = singleTar ? tarBlock.size ()
                                  : std::clamp<qint64> ( std::min ( size, target ) + ( wrapped ? MiB : 0 ), MiB, target );
    defaults.lzmaProps.reduceSize = UInt64 ( chunk );
    const qint64 blockCount = wrapped && !singleTar ? 16 : 1 + std::max<qint64> ( 0, size - 1 ) / chunk;
    const qint64 worker = cost ( chunk );
    int count = int ( std::min<qint64> ( { threads / perBlock, budget / worker, blockCount } ) );
    if ( count < 1 || ( count == 1 && size > chunk ) )
        return false;
    int capacity = count;
    if ( pipeline && count >= 2 )
    {
        // Extra slots need only input, bounded output and rounding overhead.
        // Large slots are expensive. Reserve one extra in that case.
        const qint64 slot = chunk + encodedLimit ( chunk ) + MiB;
        while ( count > 2 && count * worker > normalBudget
                && budget - count * worker < slot * std::min<qint64> ( wide ? 1 : ( count + 1 ) / 2, blockCount - count ) )
            --count;
        const qint64 extra = ( budget - count * worker ) / slot;
        capacity = int ( std::min<qint64> ( { 2 * count, count + extra, blockCount } ) );
    }

    check ( engine );
    QProcess tar;
    QFile file ( source );
    const QFileInfo before ( source );
    const auto modified = before.lastModified ();
    if ( wrapped )
    {
        if ( !singleTar )
            startTar ( tar, std::move ( tarArgs ), engine );
    }
    else if ( linked ( before ) || !file.open ( QFile::ReadOnly | QFile::Unbuffered ) || file.size () != size )
        throw Error{ "无法读取 XZ 源文件，或文件已更改。", source };
    std::vector<size_t> lengths;
    if ( pipeline && defaults.planCopy && defaults.lzmaProps.btMode != 0 && size >= 2048 * MiB )
    {
        lengths = planLzmaBlocks (
            source, quint64 ( size ), size_t ( chunk ), defaults.lzmaProps.dictSize, engine,
            [ & ] ( char* buf, qint64 n ) { return file.read ( buf, n ); }
        );
        if ( !file.seek ( 0 ) )
            throw Error{ "无法重新定位 XZ 源文件。", source };
    }
    const auto stopTar = qScopeGuard (
        [ & ]
        {
            if ( tar.state () != QProcess::NotRunning )
            {
                tar.kill ();
                tar.waitForFinished ();
            }
        }
    );
    QFile output ( destination );
    if ( !output.open ( QFile::WriteOnly | QFile::NewOnly ) )
        throw Error{ "无法创建 XZ 临时文件。", output.errorString () };
    QByteArray flags ( "\0\x01", 2 ); // Standard 7-Zip XZ CRC32 check.
    QByteArray streamHeader = flags;
    appendCrc ( streamHeader );
    write ( output, QByteArray ( "\xfd" "7zXZ\0", 6 ) + streamHeader );

    XzProgress progress;
    auto ring = std::make_unique<Block[]> ( capacity );
    // A slot can wait behind a slow predecessor without tying up a match finder.
    // At most count tasks run in this private pool. The free list never grows.
    std::vector<CLzma2EncHandle> idle ( count, nullptr );
    std::mutex encoderMutex;
    QThreadPool pool;
    pool.setMaxThreadCount ( count );
    const auto drain = qScopeGuard (
        [ & ]
        {
            progress.stop.store ( true );
            pool.waitForDone ();
            for ( auto encoder : idle )
                if ( encoder )
                    Lzma2Enc_Destroy ( encoder );
        }
    );
    QByteArray records, errors;
    qint64 completed = 0;
    quint64 submitted = 0, written = 0;
    bool eof = false;
    auto flush = [ & ]
    {
        auto& block = ring[ written % capacity ];
        while ( !block.done.tryAcquire ( 1, 35 ) )
            check ( engine );
        if ( block.error )
            std::rethrow_exception ( block.error );
        check ( engine );
        block.flush ( output, records, submitted == 1 && eof );
        completed += block.input.size ();
        ++written;
        if ( engine.progress && size )
            engine.progress ( int ( std::min ( 99.0, 100.0 * double ( completed ) / double ( size ) ) ), "正在压缩 XZ 数据" );
    };
    while ( !eof )
    {
        check ( engine );
        if ( submitted - written == quint64 ( capacity ) )
            flush ();
        auto& block = ring[ submitted % capacity ];
        if ( pipeline )
        {
            // Exact reserves avoid geometric QByteArray growth. Include padding and CRC.
            block.input.reserve ( chunk );
            block.encoded.reserve ( encodedLimit ( chunk ) + 7 );
        }
        const qint64 wanted = lengths.empty () ? chunk : qint64 ( lengths[ submitted ] );
        qint64 filled = 0;
        if ( singleTar )
        {
            block.input = std::move ( tarBlock );
            filled = chunk;
            eof = true;
        }
        else
            block.input.resize ( wanted );
        while ( filled < wanted )
        {
            check ( engine );
            auto* dst = block.input.data () + filled;
            const auto room = std::min ( wanted - filled, MiB );
            if ( wrapped )
            {
                errors = ( errors + tar.readAllStandardError () ).right ( 8192 );
                if ( !tar.bytesAvailable () )
                {
                    if ( tar.state () == QProcess::NotRunning )
                    {
                        if ( tar.exitStatus () != QProcess::NormalExit || tar.exitCode () || tar.error () == QProcess::ReadError )
                            throw Error{ "TAR 生成失败。", QString::fromUtf8 ( errors ).trimmed () };
                        eof = true;
                        break;
                    }
                    tar.waitForReadyRead ( 35 );
                    continue;
                }
            }
            const qint64 n = wrapped ? tar.read ( dst, room ) : file.read ( dst, room );
            if ( n < 0 || ( !n && wrapped ) )
                throw Error{ "读取 XZ 源数据失败。", wrapped ? tar.errorString () : file.errorString () };
            if ( !n )
            {
                eof = true;
                break;
            }
            filled += n;
        }
        if ( !lengths.empty () )
        {
            if ( filled != wanted )
                throw Error{ "压缩时源文件已更改。", source };
            eof = submitted + 1 == lengths.size ();
        }
        if ( !filled )
            break;
        block.input.resize ( filled );
        if ( !wrapped && submitted == 0 && size <= chunk )
            eof = true;
        pool.start (
            [ &, job = &block, single = submitted == 0 && eof ]
            {
                CLzma2EncHandle encoder;
                {
                    const std::lock_guard lock ( encoderMutex );
                    encoder = idle.back ();
                    idle.pop_back ();
                }
                try
                {
                    if ( !progress.stop.load () )
                        job->encode ( encoder, defaults, progress, !requested && level >= 5, single );
                }
                catch ( ... )
                {
                    job->error = std::current_exception ();
                    if ( encoder )
                        Lzma2Enc_Destroy ( encoder );
                    encoder = nullptr;
                }
                {
                    const std::lock_guard lock ( encoderMutex );
                    idle.push_back ( encoder );
                }
                job->done.release ();
            }
        );
        ++submitted;
    }
    while ( written < submitted )
        flush ();
    check ( engine );
    if ( wrapped )
    {
        if ( completed < 1024 || completed % 512 || completed < size )
            throw Error{ "TAR 生成不完整。" };
    }
    else
    {
        const QFileInfo after ( source );
        if ( completed != size || after.size () != size || modified != after.lastModified () || linked ( after ) )
            throw Error{ "压缩时源文件已更改。", source };
    }

    QByteArray index ( 1, '\0' );
    appendVli ( index, written );
    index.append ( records );
    pad ( index );
    appendCrc ( index );
    if ( quint64 ( index.size () / 4 - 1 ) > UINT32_MAX )
        throw Error{ "XZ 索引过大。" };
    write ( output, index );
    QByteArray footer;
    appendLe ( footer, quint32 ( index.size () / 4 - 1 ) );
    footer.append ( flags );
    QByteArray checksum;
    appendLe ( checksum, quint32 ( libdeflate_crc32 ( 0, footer.constData (), size_t ( footer.size () ) ) ) );
    write ( output, checksum + footer + "YZ" );
    if ( !output.flush () )
        throw Error{ "无法保存 XZ 数据。", output.errorString () };
    return true;
}
} // namespace az::detail
