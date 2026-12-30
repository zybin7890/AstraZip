#if defined( _WIN32 ) && !defined( _WIN32_WINNT )
#define _WIN32_WINNT 0x0A00
#endif
#include "archive.h"
#include "zip_index.h"
#include "zipx_names.h"

#include <algorithm>
#include <atomic>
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
#endif
// clang-format on

namespace az::detail
{
namespace
{
constexpr qint64 workerMemory = 384 * 1024 * 1024;
constexpr qint64 chunk        = 1024 * 1024;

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
bool stamp ( HANDLE f, const Entry& item )
{
    if ( !item.modifiedMs )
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

// Entries larger than the decode budget stay local and use bounded buffers.
// An empty output path requests verification only, with no temporary files.
template <typename Report>
void streamFile (
    const QString&        path,
    const QString&        archive,
    const uchar*          data,
    const Entry&          item,
    [[maybe_unused]] bool preallocate,
    Report                report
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
    if ( !verify && !out.open ( QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered ) )
        throw Error{ "无法创建文件。", path + "\n" + out.errorString () };
#ifdef Q_OS_WIN
    if ( !verify && preallocate )
        reserveOutput ( out, item.size );
#endif
    qint64  left  = item.size;
    quint32 crc   = 0;
    auto    write = [ & ] ( const uchar* src, qint64 n )
    {
        if ( n > left )
            throw Error{ "解压长度与目录不一致。", item.path };
        if ( !verify && n && out.write ( reinterpret_cast<const char*> ( src ), n ) != n )
            throw Error{ "写入文件失败。", path + "\n" + out.errorString () };
        crc = libdeflate_crc32 ( crc, src, size_t ( n ) );
        left -= n;
        report ( n );
    };
    if ( item.deflated )
    {
        z_stream z{};
        if ( inflateInit2 ( &z, -MAX_WBITS ) != Z_OK )
            throw Error{ "无法创建流式解压器。" };
        struct End
        {
            z_stream* s;
            ~End ()
            {
                inflateEnd ( s );
            }
        } end{ &z };
        auto   block = std::make_unique_for_overwrite<uchar[]> ( blockBytes );
        qint64 input = item.packed;
        for ( ;; )
        {
            if ( !z.avail_in && input )
            {
                z.avail_in = uInt ( std::min ( input, chunk ) );
                z.next_in  = const_cast<uchar*> ( data );
                input -= z.avail_in;
                data += z.avail_in;
            }
            z.next_out    = block.get ();
            z.avail_out   = uInt ( blockBytes );
            const auto rc = inflate ( &z, Z_NO_FLUSH );
            if ( rc != Z_OK && rc != Z_STREAM_END )
                throw Error{ "压缩数据损坏。", item.path };
            write ( block.get (), blockBytes - z.avail_out );
            if ( rc == Z_STREAM_END )
                break;
        }
        if ( input || z.avail_in )
            throw Error{ "压缩长度与目录不一致。", item.path };
    }
    else if ( verify )
    {
        while ( left )
        {
            const auto n = std::min ( blockBytes, left );
            write ( data, n );
            data += n;
        }
    }
    else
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
    if ( left || crc != item.dataCrc )
        throw Error{ "压缩内容或 CRC 校验失败。", item.path };
    if ( verify )
        return;
    if ( !out.flush () )
        throw Error{ "写入文件失败。", path };
    if ( item.modifiedMs )
        out.setFileTime (
            QDateTime::fromMSecsSinceEpoch ( item.modifiedMs, QTimeZone::utc () ),
            QFileDevice::FileModificationTime
        );
    out.close ();
    if ( out.error () != QFileDevice::NoError )
        throw Error{ "写入文件失败。", path };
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

void writeData ( const QString& path, const void* p, const Entry& item )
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
    ok          = stamp ( f, item ) && ok;
    ok          = CloseHandle ( f ) && ok;
    if ( !ok )
        throw Error{ "写入文件失败，请检查可用空间。", path };
#else
    QFile out ( path );
    if ( !out.open ( QIODevice::WriteOnly | QIODevice::NewOnly | QIODevice::Unbuffered )
         || ( item.size && out.write ( static_cast<const char*> ( p ), item.size ) != item.size ) )
        throw Error{ "写入文件失败", path + "\n" + out.errorString () };
    if ( item.modifiedMs )
        out.setFileTime (
            QDateTime::fromMSecsSinceEpoch ( item.modifiedMs, QTimeZone::utc () ),
            QFileDevice::FileModificationTime
        );
    out.close ();
    if ( out.error () != QFileDevice::NoError )
        throw Error{ "写入文件失败", path };
#endif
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

static int processZip ( const Archive& a, const QList<int>& indices, const QString* destination, const Engine& engine )
{
    ZipMap map ( a );
    if ( !map.data )
        throw Error{ "无法映射压缩文件，请重新打开。", a.path };
    const bool verify = !destination;
    if ( verify )
        verifyIndex ( a, map.data, engine );
    const QString base = verify ? QString () : *destination + '/';
    const int     jobs = int ( verify ? a.entries.size () : indices.size () );
    QList<int>    files;
    files.reserve ( jobs );
    QSet<QString> folders;
    const auto    memory = std::min ( workerMemory, qint64 ( std::max ( 1, engine.memoryMiB ) ) * chunk );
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
    // Single-file verify can use libdeflate up to the configured memory budget
    // instead of falling back to single-threaded zlib streaming above 64 MiB.
    if ( verify && jobs == 1 && sizeof ( void* ) == 8 )
    {
        const auto& only = a.entries.at ( 0 );
        if ( only.deflated && only.size > memberLimit && only.size <= memory )
            memberLimit = only.size;
    }
#endif
#endif
    auto needed = [ & ] ( int i )
    {
        const auto& e = a.entries.at ( i );
        if ( e.size > memberLimit )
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
            files.append ( i );
            bytes += e.size;
            largest = std::max ( largest, needed ( i ) );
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
    if ( files.isEmpty () )
    {
        if ( verify && engine.progress )
            engine.progress ( 100, a.name () );
        return 0;
    }

    // A single read-only mapping plus one reusable output buffer per worker.
    // Bound the sum of buffer capacities even for very uneven member sizes.
    int count = std::min (
        { std::max ( QThread::idealThreadCount (), 1 ),
            engine.threads > 0 ? std::min ( engine.threads, 32 ) : 10,
            int ( files.size () ) }
    );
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
    if ( !uneven && count > 1 && folders.size () > 1 && files.size () >= count * 8
         && std::all_of (
             files.cbegin (),
             files.cend (),
             [ & ] ( int i )
             {
                 return a.entries.at ( i ).size <= 64 * 1024;
             }
         ) )
        batch = std::min ( 64, int ( files.size () ) / ( count * 4 ) );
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
        const auto total   = quint64 ( bytes ) + quint64 ( files.size () );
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
    auto worker = [ & ] ( bool takeHeavy )
    {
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
                    end = std::min ( next + batch, int ( files.size () ) );
                }
                if ( engine.cancelled && engine.cancelled () )
                    throw Error{ "已取消", {}, Error::Cancelled };
                const auto& e   = a.entries.at ( files.at ( next++ ) );
                const auto* src = map.data + e.dataOffset;
                if ( e.size > memberLimit )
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
                        }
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
                    if ( libdeflate_crc32 ( 0, data, size_t ( e.size ) ) != e.dataCrc )
                        throw Error{ verify ? "CRC 校验失败。" : "CRC 校验失败，未写入目标文件夹。", e.path };
                    if ( !verify )
                        writeData ( base + e.path, data, e );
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

int testZip ( const Archive& a, const Engine& engine )
{
    return processZip ( a, {}, nullptr, engine );
}

int unpackZip ( const Archive& a, const QList<int>& indices, const QString& destination, const Engine& engine )
{
    return processZip ( a, indices, &destination, engine );
}

} // namespace az::detail
