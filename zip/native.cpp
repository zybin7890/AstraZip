#if defined( _WIN32 ) && !defined( _WIN32_WINNT )
#define _WIN32_WINNT 0x0A00
#endif
#include "archive.h"
#include "worker_cpu.h"
#include "zip_index.h"
#include "zip_restart.h"
#include "zipx_names.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <libdeflate.h>
#include <mutex>
#include <QFile>
#include <QSet>
#include <QStringDecoder>
#include <QThread>
#include <QTimeZone>
#include <thread>
#include <vector>
#include <zlib.h>
// clang-format off
#ifdef Q_OS_WIN
#include <windows.h>
#elif defined( Q_OS_LINUX )
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
// clang-format on

extern "C" libdeflate_result az_inflate_sync ( libdeflate_decompressor*, const void*, size_t, void*, size_t );
extern "C" libdeflate_result az_inflate_stream (
    libdeflate_decompressor*, const void*, size_t, void*, size_t, void*, int ( * ) ( void*, const void*, size_t )
);

namespace az::detail
{
namespace
{
constexpr qint64 workerMemory = 384 * 1024 * 1024;
constexpr qint64 chunk        = 1024 * 1024;

// The optional index is a hint, never a source of file sizes. Ignore unknown,
// truncated, duplicate or inconsistent hints and use the regular ZIP reader.
QByteArray restartTable ( const uchar* header, const az_record& r )
{
    auto left = qFromLittleEndian<quint16> ( header + 30 );
    auto p    = r.comment - left; // az_record_read validated this central record.
    QByteArray table;
    while ( left >= 4 )
    {
        const auto id = qFromLittleEndian<quint16> ( p );
        const auto n  = qFromLittleEndian<quint16> ( p + 2 );
        if ( n > left - 4 )
            return {};
        p += 4;
        left -= 4 + n;
        if ( id == zipRestartId )
        {
            if ( !table.isEmpty () || n < 16 || n % 4 || qFromLittleEndian<quint32> ( p ) != zipRestartMagic )
                return {};
            const auto span = qFromLittleEndian<quint32> ( p + 4 );
            if ( !zipRestartLayout ( r.size, span, ( n - 12 ) / 4 )
                 || libdeflate_crc32 ( 0, p, n - 4 ) != qFromLittleEndian<quint32> ( p + n - 4 ) )
                return {};
            quint64 remaining = r.packed;
            for ( int i = 8; i < n - 4; i += 4 )
            {
                const auto length = qFromLittleEndian<quint32> ( p + i );
                if ( length < 5 || length > 2 * span || length >= remaining )
                    return {};
                remaining -= length;
            }
            if ( remaining < 2 || remaining > 2 * span )
                return {};
            table = QByteArray ( reinterpret_cast<const char*> ( p + 4 ), n - 8 );
        }
        p += n;
    }
    return left ? QByteArray{} : table;
}

qint64 zipBytes ( const Archive& a )
{
    return a.adaptive ? a.innerSize : a.size;
}

class ZipMap
{
    QFile file;

public:
    const uchar* data = nullptr;
    explicit ZipMap ( const Archive& a )
        : file ( a.source () )
    {
        const auto bytes = zipBytes ( a );
        if ( bytes < 22 || quint64 ( bytes ) > PTRDIFF_MAX || !file.open ( QIODevice::ReadOnly ) )
            return;
        if ( file.size () != bytes )
            throw Error{ "压缩包已更改，请重新打开。" };
        data = file.map ( 0, bytes );
    }
    // QFile destroys its mappings when the file object goes out of scope.
};

#ifdef Q_OS_WIN
QString winName ( const QString& path )
{
    QString name = QDir::toNativeSeparators ( path );
    if ( !name.startsWith ( "\\\\?\\" ) )
        name = name.startsWith ( "\\\\" ) ? "\\\\?\\UNC\\" + name.mid ( 2 ) : "\\\\?\\" + name;
    return name;
}
bool stamp ( HANDLE f, const Entry& item, bool plainTar = false )
{
    if ( !plainTar && !item.modifiedMs )
        return true;
    ULARGE_INTEGER ft;
    ft.QuadPart = ( quint64 ( item.modifiedMs ) + 11644473600000ULL ) * 10000ULL;
    FILETIME time{ ft.LowPart, ft.HighPart };
    return SetFileTime ( f, nullptr, nullptr, &time );
}

// Large entries can be decoded directly into the temporary destination,
// avoiding both a private full-file allocation and an extra WriteFile pass.
void inflateMapped ( const QString& path, const void* data, const Entry& item, libdeflate_decompressor* codec )
{
    const auto   name = winName ( path );
    const HANDLE f    = CreateFileW (
        reinterpret_cast<LPCWSTR> ( name.utf16 () ),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if ( f == INVALID_HANDLE_VALUE )
        throw Error{ "无法创建文件。", path };
    const auto mapping = CreateFileMappingW (
        f,
        nullptr,
        PAGE_READWRITE,
        DWORD ( quint64 ( item.size ) >> 32 ),
        DWORD ( quint64 ( item.size ) ),
        nullptr
    );
    void* out = mapping ? MapViewOfFile ( mapping, FILE_MAP_WRITE, 0, 0, size_t ( item.size ) ) : nullptr;
    if ( !out )
    {
        if ( mapping )
            CloseHandle ( mapping );
        CloseHandle ( f );
        throw Error{ "无法分配输出文件空间。", path };
    }
    // Warm the mapping in small ranges so the decoder can use early pages
    // while Windows is bringing in the rest. Prefetch is only a hint.
    std::jthread warm (
        [ base = static_cast<uchar*> ( out ), bytes = size_t ( item.size ) ]
        {
            constexpr size_t block = 4 * 1024 * 1024;
            for ( size_t pos = 0; pos < bytes; pos += block )
            {
                WIN32_MEMORY_RANGE_ENTRY region{ base + pos, std::min ( block, bytes - pos ) };
                if ( !PrefetchVirtualMemory ( GetCurrentProcess (), 1, &region, 0 ) )
                    break;
            }
        }
    );
    size_t     used = 0;
    const bool good = libdeflate_deflate_decompress_ex (
                          codec,
                          data,
                          size_t ( item.packed ),
                          out,
                          size_t ( item.size ),
                          &used,
                          nullptr
                      ) == LIBDEFLATE_SUCCESS
                   && used == size_t ( item.packed )
                   && libdeflate_crc32 ( 0, out, size_t ( item.size ) ) == item.dataCrc;
    warm.join ();
    const bool unmapped = UnmapViewOfFile ( out );
    CloseHandle ( mapping );
    stamp ( f, item );
    const bool closed = CloseHandle ( f );
    if ( !good )
        throw Error{ "压缩内容或 CRC 校验失败。", item.path };
    if ( !unmapped || !closed )
        throw Error{ "写入文件失败。", item.path };
}
#endif

struct InvalidRestart
{
};

// One output buffer per worker. Each worker runs ahead by at most one segment.
// Only ordered writes, CRC combination and progress updates are serialized.
template <typename Write>
void inflateSegments ( const uchar* data, const Entry& item, const QByteArray& table, int workers, Write write )
{
    const int count = int ( table.size () / 4 );
    const auto span = qFromLittleEndian<quint32> ( table.constData () );
    std::vector<quint64> offsets ( count + 1 );
    for ( int i = 1; i < count; ++i )
        offsets[ i ] = offsets[ i - 1 ] + qFromLittleEndian<quint32> ( table.constData () + 4 * i );
    offsets[ count ] = item.packed;

    std::atomic<int> cursor{ 0 };
    int next = 0;
    std::mutex order;
    std::condition_variable ready;
    std::exception_ptr failure;
    auto decode = [ & ]
    {
        const WorkerPreference preference;
        try
        {
            const std::unique_ptr<libdeflate_decompressor, decltype ( &libdeflate_free_decompressor )> codec (
                libdeflate_alloc_decompressor (), libdeflate_free_decompressor
            );
            if ( !codec )
                throw Error{ "无法分配解压缓冲区。" };
            auto buffer = std::make_unique_for_overwrite<uchar[]> ( span );
            for ( ;; )
            {
                const int i = cursor.fetch_add ( 1, std::memory_order_relaxed );
                if ( i >= count )
                    break;
                const auto* src = data + offsets[ i ];
                const auto packed = size_t ( offsets[ i + 1 ] - offsets[ i ] );
                const auto raw = size_t ( std::min<qint64> ( span, item.size - qint64 ( i ) * span ) );
                size_t used = 0;
                if ( i != count - 1 )
                {
                    if ( az_inflate_sync ( codec.get (), src, packed, buffer.get (), raw ) != LIBDEFLATE_SUCCESS )
                        throw InvalidRestart{};
                }
                else if ( libdeflate_deflate_decompress_ex (
                              codec.get (), src, packed, buffer.get (), raw, &used, nullptr
                          ) != LIBDEFLATE_SUCCESS || used != packed )
                    throw InvalidRestart{};
                const auto crc = libdeflate_crc32 ( 0, buffer.get (), raw );
                std::unique_lock guard ( order );
                ready.wait ( guard, [ & ] { return failure || i == next; } );
                if ( failure )
                    return;
                write ( buffer.get (), qint64 ( raw ), crc );
                ++next;
                guard.unlock ();
                ready.notify_all ();
            }
        }
        catch ( ... )
        {
            std::lock_guard guard ( order );
            if ( !failure )
                failure = std::current_exception ();
            ready.notify_all ();
        }
    };
    {
        std::vector<std::jthread> threads;
        threads.reserve ( workers - 1 );
        for ( int i = 1; i < workers; ++i )
            threads.emplace_back ( decode );
        decode ();
    }
    if ( failure )
        std::rethrow_exception ( failure );
}

bool openMember ( QFile& out, [[maybe_unused]] const Entry& item )
{
    const auto flags = QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered;
#ifdef Q_OS_LINUX
    if ( item.tarPermissions )
        return out.open ( flags, item.tarPermissions );
#endif
    return out.open ( flags );
}

// Entries larger than the decode budget stay local and use bounded buffers.
// An empty output path requests verification only, with no temporary files.
template <typename Report>
int streamFile (
    const QString&        path,
    const QString&        archive,
    const uchar*          data,
    const Entry&          item,
    [[maybe_unused]] bool preallocate,
    Report                report,
    const QByteArray&     restarts = {},
    int                   workers = 1,
    bool                  plainTar = false
)
{
#ifdef Q_OS_LINUX
    // Keep recently inflated bytes hot for both the kernel copy and the CRC
    // pass. The compressed input can still be supplied in full MiB chunks.
    constexpr qint64 blockBytes = chunk / 4;
#else
    constexpr qint64 blockBytes = chunk;
#endif
    const bool verify = path.isEmpty ();
    QFile      out ( path );
    if ( !verify && !openMember ( out, item ) )
        throw Error{ "无法创建文件。", path + "\n" + out.errorString () };
#ifdef Q_OS_WIN
    if ( !verify && preallocate )
        reserveOutput ( out, item.size );
#endif
    qint64  left  = item.size, reported = 0;
    quint32 crc   = 0;
    auto    write = [ & ] ( const uchar* src, qint64 n, quint32 segmentCrc = 0 )
    {
        if ( n > left )
            throw Error{ "解压长度与目录不一致。", item.path };
        if ( !verify && n && out.write ( reinterpret_cast<const char*> ( src ), n ) != n )
            throw Error{ "写入文件失败。", path + "\n" + out.errorString () };
        if ( !plainTar )
            crc = workers > 1 ? quint32 ( crc32_combine ( crc, segmentCrc, n ) )
                              : libdeflate_crc32 ( crc, src, size_t ( n ) );
        left -= n;
        const qint64 done = item.size - left;
        report ( std::max<qint64> ( 0, done - reported ) );
        reported = std::max ( done, reported );
    };
    if ( workers > 1 )
    {
        try
        {
            inflateSegments ( data, item, restarts, workers, write );
        }
        catch ( const InvalidRestart& )
        {
            // An editor can recompress a standard member and preserve its old
            // extra fields. Retry only bad split points, never I/O or cancellation.
            // Workers have joined and the only output is our private stage.
            if ( !verify && !out.seek ( 0 ) )
                throw Error{ "无法重写解压文件。", path };
            workers = 1;
            left = item.size;
            crc = 0;
        }
    }
    if ( item.deflated && workers == 1 )
    {
        std::unique_ptr<libdeflate_decompressor, decltype ( &libdeflate_free_decompressor )> codec (
            libdeflate_alloc_decompressor (), libdeflate_free_decompressor
        );
        if ( !codec )
            throw Error{ "无法分配解压缓冲区。" };
        auto block = std::make_unique_for_overwrite<uchar[]> ( blockBytes );
        struct Sink
        {
            decltype ( write )& sink;
            std::exception_ptr  error;
        } sink{ write, {} };
        const auto result = az_inflate_stream (
            codec.get (), data, size_t ( item.packed ), block.get (), size_t ( blockBytes ), &sink,
            [] ( void* opaque, const void* bytes, size_t n ) noexcept
            {
                auto& target = *static_cast<Sink*> ( opaque );
                try
                {
                    target.sink ( static_cast<const uchar*> ( bytes ), qint64 ( n ) );
                    return 1;
                }
                catch ( ... )
                {
                    target.error = std::current_exception ();
                    return 0;
                }
            }
        );
        if ( sink.error )
            std::rethrow_exception ( sink.error );
        if ( result != LIBDEFLATE_SUCCESS )
            throw Error{ "压缩数据损坏或长度与目录不一致。", item.path };
    }
    else if ( !item.deflated && verify )
    {
        while ( left )
        {
            const auto n = std::min ( blockBytes, left );
            write ( data, n );
            data += n;
        }
    }
    else if ( !item.deflated )
    {
        // Reuse a sequential read buffer instead of faulting the input mapping
        // a second time during a large, uncompressed copy on Windows.
        QFile source ( archive );
        if ( !source.open ( QIODevice::ReadOnly | QIODevice::Unbuffered )
             || !source.seek ( qint64 ( item.dataOffset ) ) )
            throw Error{ "无法读取未压缩成员。", item.path };
        auto block = std::make_unique_for_overwrite<uchar[]> ( blockBytes );
        while ( left )
        {
            const auto n = std::min ( blockBytes, left );
            if ( source.read ( reinterpret_cast<char*> ( block.get () ), n ) != n )
                throw Error{ "压缩包读取失败。", item.path };
            write ( block.get (), n );
        }
    }
    if ( left || ( !plainTar && crc != item.dataCrc ) )
        throw Error{ "压缩内容或 CRC 校验失败。", item.path };
    // A stale restart table retries serially. Count only completed parallel segments.
    const int segments = workers > 1 ? int ( restarts.size () / 4 ) : 0;
    if ( verify )
        return segments;
    if ( !out.flush () )
        throw Error{ "写入文件失败。", path };
    if ( item.modifiedMs || plainTar )
        out.setFileTime (
            QDateTime::fromMSecsSinceEpoch ( item.modifiedMs, QTimeZone::utc () ),
            QFileDevice::FileModificationTime
        );
    out.close ();
    if ( out.error () != QFileDevice::NoError )
        throw Error{ "写入文件失败。", path };
    return segments;
}

} // namespace

#ifdef Q_OS_WIN
void reserveOutput ( QFile& file, qint64 bytes )
{
    if ( bytes < 64 * chunk )
        return;
    // Qt and the application can use distinct CRT descriptor tables. Open
    // a short-lived handle on the newly created private staging file.
    const auto name   = winName ( file.fileName () );
    const auto handle = CreateFileW (
        reinterpret_cast<LPCWSTR> ( name.utf16 () ),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr
    );
    if ( handle == INVALID_HANDLE_VALUE )
        return;
    // A hint that leaves EOF unchanged. Unsupported volumes can write normally.
    FILE_ALLOCATION_INFO hint{};
    hint.AllocationSize.QuadPart = bytes;
    SetFileInformationByHandle ( handle, FileAllocationInfo, &hint, sizeof ( hint ) );
    CloseHandle ( handle );
}
#endif

static void writeData ( const QString& path, const void* p, const Entry& item, bool plainTar )
{
#ifdef Q_OS_WIN
    const auto   name = winName ( path );
    const HANDLE f    = CreateFileW (
        reinterpret_cast<LPCWSTR> ( name.utf16 () ),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if ( f == INVALID_HANDLE_VALUE )
        throw Error{ "无法创建文件", path + "  (Win32 " + QString::number ( GetLastError () ) + ")" };
    DWORD bytes = 0;
    bool  ok    = !item.size || ( WriteFile ( f, p, DWORD ( item.size ), &bytes, nullptr ) && bytes == item.size );
    ok          = stamp ( f, item, plainTar ) && ok;
    ok          = CloseHandle ( f ) && ok;
    if ( !ok )
        throw Error{ "写入文件失败，请检查可用空间。", path };
#else
    QFile out ( path );
    if ( !openMember ( out, item )
         || ( item.size && out.write ( static_cast<const char*> ( p ), item.size ) != item.size ) )
        throw Error{ "写入文件失败", path + "\n" + out.errorString () };
    if ( item.modifiedMs || plainTar )
        out.setFileTime (
            QDateTime::fromMSecsSinceEpoch ( item.modifiedMs, QTimeZone::utc () ),
            QFileDevice::FileModificationTime
        );
    out.close ();
    if ( out.error () != QFileDevice::NoError )
        throw Error{ "写入文件失败", path };
#endif
}

void writeData ( const QString& path, const void* data, const Entry& item )
{
    writeData ( path, data, item, false );
}

// The 7-Zip library decodes comments itself. Its CLI also splits multiline
// text. Read original bytes to handle both the same as the native reader.
void readExternalZipComments ( Archive& a, const Engine& engine )
{
    Archive original;
    original.path = a.path;
    original.size = a.size;
    ZipMap       map ( original );
    az_directory d{};
    if ( !map.data || az_directory_read ( map.data, size_t ( a.size ), &d ) != AZ_OK )
        return;
    const auto comment = qsizetype ( d.eocd + 22 );
    if ( comment < a.size )
        a.comment = ZipxNames::decodeComment (
            QByteArrayView ( reinterpret_cast<const char*> ( map.data + comment ), a.size - comment ),
            a.codepage
        );
    if ( d.count != quint64 ( a.entries.size () ) || d.end - d.begin > 256u * 1024 * 1024
         || std::none_of (
             a.entries.cbegin (),
             a.entries.cend (),
             [] ( const Entry& e )
             {
                 return !e.comment.isEmpty ();
             }
         ) )
        return;
    quint64 pos = d.begin;
    for ( qsizetype i = 0; i < a.entries.size (); ++i )
    {
        if ( !( i % 256 ) && engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        az_record r{};
        if ( az_central_read ( map.data, &d, pos, &r ) != AZ_OK )
            return;
        pos = r.next;
        if ( !r.comment_len )
            continue;
        auto&     entry = a.entries[ i ];
        const int cp    = ( r.flags & 0x800 ) ? 65001 : a.codepage;
        auto      name  = ZipxNames::decodeComment (
            QByteArrayView ( reinterpret_cast<const char*> ( r.name ), qsizetype ( r.name_len ) ),
            cp
        );
        name.replace ( '\\', '/' );
        if ( entry.folder && name.endsWith ( '/' ) )
            name.chop ( 1 );
        if ( name == QString ( entry.path ).replace ( '\\', '/' ) )
            entry.comment = ZipxNames::decodeComment (
                QByteArrayView ( reinterpret_cast<const char*> ( r.comment ), qsizetype ( r.comment_len ) ),
                cp
            );
    }
}

bool readZip ( Archive& a, const Engine& engine )
{
    ZipMap map ( a );
    if ( !map.data )
        return false;
    az_directory d{};
    const auto   result = az_directory_read ( map.data, size_t ( a.size ), &d );
    if ( result == AZ_UNSUPPORTED )
        return false;
    if ( result != AZ_OK )
        throw Error{ "ZIP 中央目录损坏。" };
    // Archive comments belong to the end record, even if a later member
    // needs a different decoder (for example LZMA in a ZIPX file).
    const auto comment       = qsizetype ( d.eocd + 22 );
    const auto decodeComment = [] ( const uchar* data, qsizetype length, int cp = 0 )
    {
        const QByteArrayView bytes ( reinterpret_cast<const char*> ( data ), length );
        return ZipxNames::decodeComment ( bytes, cp );
    };
    if ( comment < a.size )
        a.comment = decodeComment ( map.data + comment, a.size - comment );
    // Limit allocations before converting the on-disk count to a Qt index.
    // Apply the external listing budget to the central directory as well.
    if ( d.count > 1'000'000 || d.end - d.begin > 256u * 1024 * 1024 )
        return false;
    std::vector<std::pair<quint64, quint64>> ranges;
    ranges.reserve ( d.count );
    QList<Entry> items;
    QHash<quint64, QByteArray> restarts;
    items.reserve ( d.count );
    bool macNames = false;
    // Bind the local zone once per archive. Resolving the system zone for
    // every DOS timestamp dominates indexing large directories.
    const auto zone    = QTimeZone::systemTimeZone ();
    quint32    lastDos = 0;
    qint64     lastUtc = 0;
    quint64    pos     = d.begin;
    for ( quint64 i = 0; i < d.count; ++i )
    {
        if ( ( i % 256 == 0 ) && engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        az_record  r{};
        const auto state = az_record_read ( map.data, &d, pos, &r );
        if ( state == AZ_UNSUPPORTED )
            return false;
        if ( state != AZ_OK )
            throw Error{ "ZIP 文件头或数据范围不一致。" };
        if ( r.method == 8 && r.size > chunk )
        {
            auto table = restartTable ( map.data + pos, r );
            if ( !table.isEmpty () )
                restarts.insert ( r.offset, std::move ( table ) );
        }
        ranges.emplace_back ( r.start, r.end );
        pos = r.next;
        QByteArrayView name ( reinterpret_cast<const char*> ( r.name ), qsizetype ( r.name_len ) );
        // Legacy Unix tools can omit bit 11 despite writing valid UTF-8.
        // Never reinterpret DOS/Windows names or accept malformed UTF-8.
        const bool mac = r.host == 7 || r.host == 19;
        if ( !( r.flags & 0x800 ) && !( engine.zipUnixUtf8 && ( r.host == 3 || mac ) )
             && std::any_of (
                 name.cbegin (),
                 name.cend (),
                 [] ( char c )
                 {
                     return ( uchar ( c ) & 0x80 ) != 0;
                 }
             ) )
            return false; // Legacy ZIP names use the codec's code-page handling.
        if ( !name.isValidUtf8 () )
            return false;
        Entry e;
        e.path = QStringDecoder ( QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom ) ( name );
        e.path.replace ( '\\', '/' );
        macNames |= mac || e.path.startsWith ( QLatin1String ( "__MACOSX/" ) );
        e.folder = e.path.endsWith ( '/' ) || ( r.attributes & 16 ) || ( r.attributes >> 28 ) == 4;
        e.link   = ( r.attributes >> 28 ) == 10 || ( r.attributes & 0x400 );
        if ( e.folder && e.path.endsWith ( '/' ) )
            e.path.chop ( 1 );
        if ( e.folder && r.size != 0 )
            throw Error{ "目录条目含有文件数据。", e.path };
        e.packed      = r.packed;
        e.size        = r.size;
        e.deflated    = r.method == 8;
        e.method      = e.deflated ? QStringLiteral ( "Deflate" ) : QStringLiteral ( "Store" );
        e.dataOffset  = r.offset;
        e.dataCrc     = r.crc;
        e.zipMetadata = r.metadata;
        if ( !e.folder )
            e.crc = QString::asprintf ( "%08X", unsigned ( r.crc ) );
        if ( r.comment_len )
            e.comment = decodeComment ( r.comment, qsizetype ( r.comment_len ), ( r.flags & 0x800 ) ? 65001 : 0 );
        const quint32 dos = r.mtime_ms || !r.date ? 0 : ( quint32 ( r.date ) << 16 ) | r.time;
        if ( !items.isEmpty () && r.mtime_ms == lastUtc && dos == lastDos )
        {
            e.modifiedMs = items.constLast ().modifiedMs;
            e.modified   = items.constLast ().modified;
        }
        else
        {
            QDateTime stamp;
            if ( r.mtime_ms )
            {
                stamp        = zone.isValid () ? QDateTime::fromMSecsSinceEpoch ( r.mtime_ms, zone )
                                               : QDateTime::fromMSecsSinceEpoch ( r.mtime_ms );
                e.modifiedMs = r.mtime_ms;
            }
            else if ( r.date )
            {
                QDate date ( ( r.date >> 9 ) + 1980, ( r.date >> 5 ) & 15, r.date & 31 );
                QTime time ( r.time >> 11, ( r.time >> 5 ) & 63, 2 * ( r.time & 31 ) );
                if ( date.isValid () && time.isValid () )
                {
                    stamp        = zone.isValid () ? QDateTime ( date, time, zone ) : QDateTime ( date, time );
                    e.modifiedMs = stamp.toMSecsSinceEpoch ();
                }
            }
            if ( e.modifiedMs )
                e.modified = stamp.toString ( QStringLiteral ( "yyyy-MM-dd HH:mm:ss" ) );
            lastDos = dos;
            lastUtc = r.mtime_ms;
        }
        if ( e.folder )
            e.attributes = "D";
        else if ( r.attributes & 1 )
            e.attributes = "R";
        else
            e.attributes = "A";
        items.append ( std::move ( e ) );
    }
    if ( pos != d.end )
        return false;
    std::sort ( ranges.begin (), ranges.end () );
    for ( size_t i = 1; i < ranges.size (); ++i )
        if ( ranges[ i ].first < ranges[ i - 1 ].second )
            throw Error{ "ZIP 条目数据重叠，无法安全解压。" };
    a.entries   = std::move ( items );
    a.zipRestarts = std::move ( restarts );
    a.format    = "zip";
    a.nativeZip = true;
    a.macNames  = macNames;
    return true;
}

QByteArray readMember ( const Archive& a, const Entry& e )
{
    ZipMap map ( a );
    if ( !map.data )
        throw Error{ "无法读取压缩文件。", a.path };
    const uchar* source = map.data + e.dataOffset;
    QByteArray   bytes ( e.size, Qt::Uninitialized );
    if ( !e.deflated )
    {
        if ( e.size )
            memcpy ( bytes.data (), source, size_t ( e.size ) );
    }
    else
    {
        auto* codec = libdeflate_alloc_decompressor ();
        if ( !codec )
            throw Error{ "无法分配解码器。" };
        size_t     used   = 0;
        const auto status = libdeflate_deflate_decompress_ex (
            codec,
            source,
            size_t ( e.packed ),
            bytes.data (),
            size_t ( e.size ),
            &used,
            nullptr
        );
        libdeflate_free_decompressor ( codec );
        if ( status != LIBDEFLATE_SUCCESS || used != size_t ( e.packed ) )
            throw Error{ "压缩数据损坏。", e.path };
    }
    if ( libdeflate_crc32 ( 0, bytes.constData (), size_t ( bytes.size () ) ) != e.dataCrc )
        throw Error{ "CRC 校验失败。", e.path };
    return bytes;
}

void setComment ( const QString& path, const QString& text, bool utf8 )
{
    auto bytes = utf8 ? text.toUtf8 () : text.toLocal8Bit ();
    // ZIP has no encoding flag for the archive comment. Never silently
    // replace characters or create legacy bytes ambiguous with valid UTF-8.
    if ( !utf8
         && ( QString::fromLocal8Bit ( bytes ) != text
              || ( bytes.isValidUtf8 () && QString::fromUtf8 ( bytes ) != text ) ) )
        bytes = text.toUtf8 ();
    if ( bytes.size () > 65535 || bytes.contains ( "PK\x05\x06" ) )
        throw Error{ "注释过长或包含非法控制字符。" };
    QFile file ( path );
    if ( !file.open ( QIODevice::ReadWrite ) )
        throw Error{ "无法修改注释。", path };
    const auto size = file.size ();
    uchar*     map  = size >= 22 && quint64 ( size ) <= PTRDIFF_MAX ? file.map ( 0, size ) : nullptr;
    if ( !map )
        throw Error{ "仅支持修改普通 ZIP 文件的注释。" };
    az_directory dir{};
    const auto   status = az_directory_read ( map, size_t ( size ), &dir );
    file.unmap ( map );
    const char len[] = { char ( bytes.size () & 255 ), char ( bytes.size () >> 8 ) };
    if ( status != AZ_OK || !file.seek ( qint64 ( dir.eocd + 20 ) ) || file.write ( len, 2 ) != 2
         || file.write ( bytes ) != bytes.size () || !file.resize ( file.pos () ) || !file.flush () )
        throw Error{ "无法修改 ZIP 注释。", path };
}

// Recheck the on-disk records against the index used for dispatch. The UI
// aggregates sizes into directories and appends synthetic parents, so only the
// raw records can tell us the true length of a compressed empty directory.
static void verifyIndex ( const Archive& a, const uchar* data, const Engine& engine )
{
    az_directory directory{};
    if ( az_directory_read ( data, size_t ( zipBytes ( a ) ), &directory ) != AZ_OK
         || directory.count > quint64 ( a.entries.size () ) )
        throw Error{ "ZIP 中央目录已更改或损坏。", a.path };
    Engine verifier;
    verifier.cancelled = engine.cancelled;
    auto pos           = directory.begin;
    for ( qsizetype i = 0; i < a.entries.size (); ++i )
    {
        if ( i % 256 == 0 && engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const auto& item = a.entries.at ( i );
        if ( item.synthetic != ( quint64 ( i ) >= directory.count ) )
            throw Error{ "ZIP 中央目录已更改。", a.path };
        if ( item.synthetic )
            continue;
        az_record r{};
        if ( az_record_read ( data, &directory, pos, &r ) != AZ_OK || item.dataOffset != r.offset
             || item.dataCrc != r.crc || item.deflated != ( r.method == 8 )
             || ( item.folder ? r.size != 0 : quint64 ( item.size ) != r.size || quint64 ( item.packed ) != r.packed ) )
            throw Error{ "ZIP 文件头或目录已更改。", item.path };
        pos = r.next;
        if ( item.folder && ( r.method || r.crc ) )
            verifyZipPayload (
                QByteArrayView ( reinterpret_cast<const char*> ( data + r.offset ), qsizetype ( r.packed ) ),
                item.deflated,
                0,
                r.crc,
                item.path,
                verifier
            );
    }
    if ( pos != directory.end )
        throw Error{ "ZIP 中央目录不完整。", a.path };
}

static int processZipOrTar (
    const Archive& a, const QList<int>& indices, const QString* destination, const Engine& engine, int* deflateSegments
)
{
    ZipMap map ( a );
    if ( !map.data )
        throw Error{ "无法映射压缩文件，请重新打开。", a.path };
    const bool verify = !destination;
    if ( a.nativeTar )
        verifyPlainTar ( a, engine, map.data );
    else if ( verify )
        verifyIndex ( a, map.data, engine );
    const QString base = verify ? QString () : *destination + '/';
    const int     jobs = int ( verify ? a.entries.size () : indices.size () );
    QList<int>    files;
    files.reserve ( jobs );
    QSet<QString> folders;
    const auto    memory = std::min ( workerMemory, qint64 ( std::max ( 1, engine.memoryMiB ) ) * chunk );
    const int threadLimit = std::min (
        std::max ( QThread::idealThreadCount (), 1 ), engine.threads > 0 ? std::min ( engine.threads, 32 ) : 10
    );
    QList<std::pair<int, int>> segmented;
    auto segmentWorkers = [ & ] ( const Entry& e )
    {
        // Prefer the existing whole-member pool for many independent files
        // that already fit in the memory budget together.
        if ( !e.deflated || threadLimit <= 1 || a.zipRestarts.isEmpty ()
             || ( jobs >= threadLimit && a.zipRestarts.size () >= threadLimit && e.size <= memory / threadLimit ) )
            return 1;
        const auto it = a.zipRestarts.constFind ( e.dataOffset );
        if ( it == a.zipRestarts.cend () )
            return 1;
        const auto span = qFromLittleEndian<quint32> ( it->constData () );
        return std::min ( { threadLimit, int ( it->size () / 4 ), int ( memory / span ) } );
    };
#ifdef Q_OS_LINUX
    // Keep the full worker pool budget, but avoid faulting a large anonymous
    // buffer for one member when the staged file can be written in chunks.
    const auto memberLimit = std::min ( memory, ( verify ? 64 : 192 ) * chunk );
#else
    auto memberLimit = verify ? std::min ( memory, 64 * chunk ) : memory;
#ifdef Q_OS_WIN
    // File-backed pages are reclaimable. Limit the direct view to a single
    // large output on machines with ample physical memory and default settings.
    if ( !verify && jobs == 1 && memory == workerMemory && sizeof ( void* ) == 8 )
    {
        const auto& only = a.entries.at ( indices.first () );
        if ( only.deflated && only.size > memory && only.size <= 1536 * chunk )
        {
            MEMORYSTATUSEX status{};
            status.dwLength = sizeof ( status );
            if ( GlobalMemoryStatusEx ( &status ) && status.ullAvailPhys >= quint64 ( only.size ) * 4 )
                memberLimit = only.size;
        }
    }
    // Single-file tests can inflate the whole member in one pass when
    // its output fits the budget, without sliding the history window.
    if ( verify && jobs == 1 && sizeof ( void* ) == 8 )
    {
        const auto& only = a.entries.at ( 0 );
        if ( only.deflated && only.size > memberLimit && only.size <= memory )
            memberLimit = only.size;
    }
#endif
#endif
    const auto streamLimit = a.nativeTar ? std::min ( memberLimit, 8 * chunk ) : memberLimit;
    auto needed = [ & ] ( int i )
    {
        const auto& e = a.entries.at ( i );
        if ( e.size > streamLimit )
            return chunk;
        return e.deflated ? std::clamp<qint64> ( e.size, 1, memory ) : qint64 ( 0 );
    };
    qint64 bytes = 0, largest = 1;
    int    streamed = 0;
    for ( int j = 0; j < jobs; ++j )
    {
        const int   i = verify ? j : indices.at ( j );
        const auto& e = a.entries.at ( i );
        if ( !e.folder )
        {
            const auto workers = segmentWorkers ( e );
            if ( workers > 1 )
                segmented.emplaceBack ( i, workers );
            else
            {
                files.append ( i );
                largest = std::max ( largest, needed ( i ) );
            }
            bytes += e.size;
            if ( e.deflated && e.size > memberLimit )
                ++streamed;
        }
        if ( verify )
            continue;
        const QString parent = e.folder ? e.path : e.parent ();
        if ( !parent.isEmpty () )
            folders.insert ( parent );
    }
    QList<QString> sortedFolders = folders.values ();
    std::sort ( sortedFolders.begin (), sortedFolders.end () );
#ifdef Q_OS_WIN
    QSet<QString> madeDirs;
    madeDirs.reserve ( sortedFolders.size () * 2 );
    auto createFast = [ & ] ( const QString& rel )
    {
        if ( madeDirs.contains ( rel ) )
            return;
        const auto slash = rel.lastIndexOf ( '/' );
        if ( slash > 0 )
        {
            const auto parent = rel.left ( slash );
            if ( !madeDirs.contains ( parent ) )
            {
                if ( !QDir ().mkpath ( base + parent ) )
                    throw Error{ "无法创建文件夹。", base + parent };
                QString cur = parent;
                while ( !cur.isEmpty () && !madeDirs.contains ( cur ) )
                {
                    madeDirs.insert ( cur );
                    const auto s = cur.lastIndexOf ( '/' );
                    cur          = s > 0 ? cur.left ( s ) : QString{};
                }
            }
        }
        const auto nativeDir = winName ( base + rel );
        if ( !CreateDirectoryW ( reinterpret_cast<LPCWSTR> ( nativeDir.utf16 () ), nullptr ) )
        {
            const DWORD err = GetLastError ();
            if ( err != ERROR_ALREADY_EXISTS )
            {
                if ( !QDir ().mkpath ( base + rel ) )
                    throw Error{ "无法创建文件夹。", base + rel };
            }
        }
        madeDirs.insert ( rel );
    };
    for ( const auto& folder : sortedFolders )
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        createFast ( folder );
    }
#else
    for ( const auto& folder : sortedFolders )
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        if ( !QDir ().mkpath ( base + folder ) )
            throw Error{ "无法创建文件夹。", base + folder };
    }
#endif
    if ( files.isEmpty () && segmented.isEmpty () )
    {
        if ( verify && engine.progress )
            engine.progress ( 100, a.name () );
        return 0;
    }

    // A single read-only mapping plus one reusable output buffer per worker.
    // Bound the sum of buffer capacities even for very uneven member sizes.
    int count = std::min ( threadLimit, int ( files.size () ) );
    // Allocate the largest entries first. With descending sizes, each worker's
    // first item bounds its buffer, so we only need to budget the top N.
    const bool uneven   = largest * count > memory;
    int        heavyEnd = 0, helpers = 0;
    if ( uneven )
    {
        std::sort (
            files.begin (),
            files.end (),
            [ & ] ( int x, int y )
            {
                return needed ( x ) > needed ( y );
            }
        );
        qint64 reserved = 0;
        for ( int i = 0; i < count; ++i )
        {
            const auto cost = needed ( files.at ( i ) );
            if ( cost > memory - reserved )
            {
                // The next large member does not fit, but the archive may
                // also contain many small files. Assign only the affordable
                // suffix to extra workers. Each helper keeps its own share
                // of the unused budget for the lifetime of its buffer.
                const auto spare = memory - reserved;
                for ( int n = count - i; n > 0; --n )
                {
                    const auto limit = spare / n;
                    const auto first = std::partition_point (
                        files.cbegin () + i,
                        files.cend (),
                        [ & ] ( int index )
                        {
                            return needed ( index ) > limit;
                        }
                    );
                    if ( files.cend () - first >= n )
                    {
                        heavyEnd = int ( first - files.cbegin () );
                        helpers  = n;
                        break;
                    }
                }
                count = i;
                break;
            }
            reserved += cost;
        }
    }
    // Windows serializes many simultaneous creates in one directory. Let
    // workers claim short runs of nearby small files so they reach different
    // directories. Keep several runs per worker for load balancing.
    int batch = 1;
#ifdef Q_OS_WIN
    if ( !uneven && count > 1 && folders.size () > 1 && files.size () >= count * 8 )
    {
        const auto large = [ & ] ( int i ) { return a.entries.at ( i ).size > 64 * 1024; };
        const int bigger = int ( std::count_if ( files.cbegin (), files.cend (), large ) );
        const int small = int ( files.size () ) - bigger;
        if ( small >= count * 8 && small >= bigger )
        {
            // A few larger members should not disable directory locality
            // for the entire archive. Claim those individually first.
            if ( bigger )
            {
                std::stable_partition ( files.begin (), files.end (), large );
                heavyEnd = bigger;
            }
            batch = std::min ( 64, small / ( count * 4 ) );
        }
    }
#endif
#ifdef Q_OS_WIN
    // Faulting a large input view and tearing it down after the workers join
    // can cost more than reading each packed range into a reusable buffer.
    // Reserve both buffers per worker, without reducing the worker count.
    std::unique_ptr<void, decltype ( &CloseHandle )> input ( nullptr, CloseHandle );
    qint64                                           packedCapacity = 0;
    if ( !uneven && count > 1 && largest >= chunk && largest < 64 * chunk )
    {
        for ( int i : std::as_const ( files ) )
        {
            const auto& e = a.entries.at ( i );
            if ( e.deflated && e.size <= memory )
                packedCapacity = std::max ( packedCapacity, e.packed );
        }
        if ( packedCapacity >= chunk && packedCapacity <= memory / count - largest )
        {
            const auto name = winName ( a.source () );
            HANDLE     f    = CreateFileW (
                qUtf16Printable ( name ),
                GENERIC_READ,
                FILE_SHARE_READ,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            if ( f != INVALID_HANDLE_VALUE )
            {
                input.reset ( f );
                LARGE_INTEGER size{};
                if ( !GetFileSizeEx ( f, &size ) || size.QuadPart != zipBytes ( a ) )
                    throw Error{ "压缩包已更改，请重新打开。", a.path };
            }
        }
    }
#endif
    std::atomic<int>     heavyCursor{ 0 }, cursor{ heavyEnd };
    std::atomic<quint64> done{ 0 };
    std::atomic_bool     failed{ false };
    std::mutex           lock;
    std::exception_ptr   failure;
    std::atomic<int>     previous{ -1 };
    auto                 advance = [ & ] ( quint64 add, const QString& name )
    {
        if ( !engine.progress )
            return;
        const auto current = done.fetch_add ( add, std::memory_order_relaxed ) + add;
        const auto total   = quint64 ( bytes ) + quint64 ( files.size () + segmented.size () );
        const int  percent =
            current == total ? 100 : std::min ( 99, int ( 100.0 * double ( current ) / double ( total ) ) );
        if ( percent <= previous.load ( std::memory_order_relaxed ) )
            return;
        std::lock_guard guard ( lock );
        if ( percent > previous )
        {
            previous = percent;
            engine.progress ( percent, name );
        }
    };
    // Run one large member at a time so its buffers and threads never
    // multiply the whole-member pool's memory or concurrency limits.
    for ( const auto& [ index, workers ] : std::as_const ( segmented ) )
    {
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const auto& e = a.entries.at ( index );
        const int decoded = streamFile (
            verify ? QString () : base + e.path, a.source (), map.data + e.dataOffset, e, engine.preallocate,
            [ & ] ( qint64 n )
            {
                if ( engine.cancelled && engine.cancelled () )
                    throw Error{ "已取消", {}, Error::Cancelled };
                advance ( quint64 ( n ), e.path );
            },
            a.zipRestarts.constFind ( e.dataOffset ).value (), workers
        );
        if ( deflateSegments )
            *deflateSegments += decoded;
        advance ( 1, e.path );
    }
    if ( files.isEmpty () )
        return streamed;

    auto worker = [ & ] ( bool takeHeavy )
    {
        const WorkerPreference preference;
        try
        {
            const std::unique_ptr<libdeflate_decompressor, decltype ( &libdeflate_free_decompressor )> codec (
                libdeflate_alloc_decompressor (),
                libdeflate_free_decompressor
            );
            if ( !codec )
                throw Error{ "无法分配解压缓冲区。" };
            std::unique_ptr<char[]> buffer;
#ifdef Q_OS_WIN
            std::unique_ptr<char[]> packed;
#endif
            qint64 capacity = 0;
            int    next = 0, end = 0;
            while ( !failed.load ( std::memory_order_relaxed ) )
            {
                if ( next == end )
                {
                    // Once the large jobs have all been claimed, their
                    // workers can also consume the shared small-file queue.
                    if ( takeHeavy )
                    {
                        next      = heavyCursor.fetch_add ( 1, std::memory_order_relaxed );
                        takeHeavy = next < heavyEnd;
                    }
                    if ( !takeHeavy )
                        next = cursor.fetch_add ( batch, std::memory_order_relaxed );
                    if ( next >= files.size () )
                        break;
                    end = std::min ( next + ( takeHeavy ? 1 : batch ), int ( files.size () ) );
                }
                if ( engine.cancelled && engine.cancelled () )
                    throw Error{ "已取消", {}, Error::Cancelled };
                const auto& e   = a.entries.at ( files.at ( next++ ) );
                const auto* src = map.data + e.dataOffset;
                if ( e.size > streamLimit )
                {
                    buffer.reset ();
                    capacity = 0;
                    streamFile (
                        verify ? QString () : base + e.path,
                        a.source (),
                        src,
                        e,
                        engine.preallocate,
                        [ & ] ( qint64 n )
                        {
                            if ( failed.load ( std::memory_order_relaxed )
                                 || ( engine.cancelled && engine.cancelled () ) )
                                throw Error{ "已取消", {}, Error::Cancelled };
                            advance ( quint64 ( n ), e.path );
                        },
                        {}, 1, a.nativeTar
                    );
                    advance ( 1, e.path );
                    continue;
                }
                const void* data = src;
#ifdef Q_OS_WIN
                if ( !verify && engine.preallocate && e.deflated && e.size >= 64 * 1024 * 1024 )
                {
                    inflateMapped ( base + e.path, data, e, codec.get () );
                }
                else
#endif
                {
                    if ( e.deflated )
                    {
                        if ( !buffer || capacity < e.size )
                        {
                            capacity = uneven ? std::max<qint64> ( 1, e.size )
                                              : std::min ( largest, std::max ( e.size, capacity * 2 + 65536 ) );
                            buffer.reset ();
                            buffer = std::make_unique_for_overwrite<char[]> ( size_t ( capacity ) );
                        }
#ifdef Q_OS_WIN
                        if ( input && e.packed >= chunk )
                        {
                            if ( !packed )
                                packed = std::make_unique_for_overwrite<char[]> ( size_t ( packedCapacity ) );
                            // Synchronous handle, explicit 64-bit position per read. A separate
                            // seek would race with reads from other workers on the same handle.
                            OVERLAPPED pos{};
                            pos.Offset     = DWORD ( e.dataOffset );
                            pos.OffsetHigh = DWORD ( e.dataOffset >> 32 );
                            DWORD got      = 0;
                            if ( !ReadFile ( input.get (), packed.get (), DWORD ( e.packed ), &got, &pos )
                                 || got != e.packed )
                                throw Error{ "无法读取压缩数据。", e.path };
                            data = packed.get ();
                        }
#endif
                        size_t consumed = 0;
                        if ( libdeflate_deflate_decompress_ex (
                                 codec.get (),
                                 data,
                                 size_t ( e.packed ),
                                 buffer.get (),
                                 size_t ( e.size ),
                                 &consumed,
                                 nullptr
                             ) != LIBDEFLATE_SUCCESS
                             || consumed != size_t ( e.packed ) )
                            throw Error{ "压缩数据损坏。", e.path };
                        data = buffer.get ();
                    }
                    if ( !a.nativeTar && libdeflate_crc32 ( 0, data, size_t ( e.size ) ) != e.dataCrc )
                        throw Error{ verify ? "CRC 校验失败。" : "CRC 校验失败，未写入目标文件夹。", e.path };
                    if ( !verify )
                        writeData ( base + e.path, data, e, a.nativeTar );
                }
                advance ( quint64 ( e.size ) + 1, e.path );
            }
        }
        catch ( ... )
        {
            std::lock_guard guard ( lock );
            if ( !failure )
                failure = std::current_exception ();
            failed.store ( true );
        }
    };
    {
        std::vector<std::jthread> threads;
        threads.reserve ( size_t ( count + helpers - 1 ) );
        for ( int i = 1; i < count; ++i )
            threads.emplace_back ( worker, heavyEnd > 0 );
        for ( int i = 0; i < helpers; ++i )
            threads.emplace_back ( worker, false );
        worker ( heavyEnd > 0 );
    }
    if ( failure )
        std::rethrow_exception ( failure );
    return streamed;
}

int testZip ( const Archive& a, const Engine& engine, int* deflateSegments )
{
    return processZipOrTar ( a, {}, nullptr, engine, deflateSegments );
}

int unpackZipOrTar (
    const Archive& a, const QList<int>& indices, const QString& destination, const Engine& engine, int* deflateSegments
)
{
    const int streams = processZipOrTar ( a, indices, &destination, engine, deflateSegments );
    if ( !a.nativeTar )
        return streams;
    // Child creation changes a directory's mtime. Set explicit folder times
    // last, only inside our private staging tree, before any merge or rename.
    for ( const int i : indices )
    {
        const auto& e = a.entries.at ( i );
        if ( !e.folder || e.synthetic )
            continue;
        if ( engine.cancelled && engine.cancelled () )
            throw Error{ "已取消", {}, Error::Cancelled };
        const auto path = destination + '/' + e.path;
#ifdef Q_OS_WIN
        const auto name = winName ( path );
        const HANDLE f = CreateFileW (
            qUtf16Printable ( name ), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr
        );
        BY_HANDLE_FILE_INFORMATION info{};
        const bool ok = f != INVALID_HANDLE_VALUE && GetFileInformationByHandle ( f, &info )
                     && ( info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY )
                     && !( info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) && stamp ( f, e, true );
        if ( f == INVALID_HANDLE_VALUE || !CloseHandle ( f ) || !ok )
            throw Error{ "无法设置 TAR 目录时间。", e.path };
#elif defined( Q_OS_LINUX )
        const int fd = ::open ( QFile::encodeName ( path ).constData (), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC );
        const timespec times[ 2 ]{ { 0, UTIME_OMIT }, { time_t ( e.modifiedMs / 1000 ), 0 } };
        const bool ok = fd >= 0 && !::futimens ( fd, times );
        if ( fd < 0 || ::close ( fd ) || !ok )
            throw Error{ "无法设置 TAR 目录时间。", e.path };
#endif
    }
    return streams;
}

} // namespace az::detail
