#include "zip_writer.h"
#include "worker_cpu.h"

#include "adaptive.h"
#include "archive.h"
#include "deflate_cpu.h"
#include "iso_writer.h"
#include "seven_blocks.h"
#include "zip_restart.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <libdeflate.h>
#include <limits>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSet>
#include <QStringDecoder>
#include <QtEndian>
#include <QThread>
#include <QThreadPool>
#include <QTimeZone>
#include <vector>
#include <zlib.h>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace az::detail
{
namespace
{
constexpr int MiB             = 1024 * 1024;
constexpr int dictionaryBytes = 32768;
constexpr int restartSpan     = 8 * MiB;

QString decodeName ( QByteArrayView bytes )
{
    // UTF-8 file names have no signature. A leading U+FEFF is file data.
    return QStringDecoder ( QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom ) ( bytes );
}

void checkpoint ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

struct Member
{
    QString    path;
    QByteArray name;
    QByteArray restart;
    quint64    size = 0, modified = 0, accessed = 0, created = 0;
    quint32    attributes = 0, dosTime = 0;
    bool       directory = false;
#ifndef Q_OS_WIN
    dev_t    device{};
    ino_t    inode{};
    uid_t    uid{};
    gid_t    gid{};
    timespec changed{};
#endif
    quint64 start = 0, packed = 0;
    quint32 crc     = 0;
    bool    deflate = false, wide = false;
};

#ifdef Q_OS_WIN
QString native ( const QString& path )
{
    auto name = QDir::toNativeSeparators ( path );
    if ( !name.startsWith ( "\\\\?\\" ) )
        name = name.startsWith ( "\\\\" ) ? "\\\\?\\UNC\\" + name.mid ( 2 ) : "\\\\?\\" + name;
    return name;
}
quint64 ticks ( FILETIME value )
{
    return quint64 ( value.dwHighDateTime ) << 32 | value.dwLowDateTime;
}
template <typename Info>
void identify ( Member& m, const Info& info )
{
    m.attributes = info.dwFileAttributes;
    if ( m.attributes & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE ) )
        throw Error{ "源文件夹含有链接或特殊项目。", m.path };
    m.directory = m.attributes & FILE_ATTRIBUTE_DIRECTORY;
    if ( !m.directory )
        m.size = quint64 ( info.nFileSizeHigh ) << 32 | info.nFileSizeLow;
    m.modified = ticks ( info.ftLastWriteTime );
    m.accessed = ticks ( info.ftLastAccessTime );
    m.created  = ticks ( info.ftCreationTime );
    FILETIME local{};
    WORD     date = 0, time = 0;
    if ( FileTimeToLocalFileTime ( &info.ftLastWriteTime, &local ) && FileTimeToDosDateTime ( &local, &date, &time ) )
        m.dosTime = quint32 ( date ) << 16 | time;
}
#else
quint64 ticks ( const timespec& ts )
{
    return 116444736000000000ULL + quint64 ( ts.tv_sec ) * 10000000 + ts.tv_nsec / 100;
}
void identify ( Member& m )
{
    struct stat st{};
    if ( lstat ( QFile::encodeName ( m.path ).constData (), &st )
         || ( !S_ISDIR ( st.st_mode ) && !S_ISREG ( st.st_mode ) ) )
        throw Error{ "无法读取源文件或目录，或项目是链接。", m.path };
    m.directory  = S_ISDIR ( st.st_mode );
    m.size       = m.directory ? 0 : st.st_size;
    m.device     = st.st_dev;
    m.inode      = st.st_ino;
    m.uid        = st.st_uid;
    m.gid        = st.st_gid;
    m.changed    = st.st_ctim;
    m.attributes = quint32 ( st.st_mode ) << 16 | ( m.directory ? 0x10 : 0x20 );
    if ( !( st.st_mode & ( S_IWUSR | S_IWGRP | S_IWOTH ) ) )
        m.attributes |= 1;
    m.modified      = ticks ( st.st_mtim );
    m.accessed      = ticks ( st.st_atim );
    const auto dt   = QDateTime::fromSecsSinceEpoch ( st.st_mtim.tv_sec );
    const auto date = dt.date ();
    const auto time = dt.time ();
    if ( dt.isValid () && date.year () >= 1980 && date.year () <= 2107 )
        m.dosTime = quint32 ( ( date.year () - 1980 ) << 9 | date.month () << 5 | date.day () ) << 16
                  | quint32 ( time.hour () << 11 | time.minute () << 5 | time.second () / 2 );
}
#endif

// Complete the walk before creating any output. Keep the Win32 enumeration
// records, including 100 ns timestamps, instead of stat'ing every child again.
bool collect ( std::vector<Member>& list, const QStringList& inputs, const Engine& engine, const Pack& options )
{
    QSet<QString>       names;
    std::vector<size_t> pending;
    auto                append = [ & ] ( Member m, const QString& relative )
    {
        checkpoint ( engine );
        if ( !relative.isValidUtf16 () || !validPath ( relative ) )
            throw Error{ "文件名不适合跨平台压缩。", relative };
        if ( !m.directory && options.excludes ( relative ) )
            return true;
        m.name = relative.toUtf8 ();
        if ( m.directory )
            m.name += '/';
        if ( ( !m.dosTime && options.format != "iso" ) || m.name.size () > UINT16_MAX || m.size > quint64 ( INT64_MAX ) )
            return false;
#ifdef Q_OS_WIN
        if ( m.attributes & FILE_ATTRIBUTE_ENCRYPTED )
            return false;
#endif
        bool ascii = true;
        for ( QChar ch : relative )
        {
            if ( ch.unicode () >= 128 )
            {
                ascii = false;
                break;
            }
        }
        const auto key =
            ascii ? relative.toLower () : relative.normalized ( QString::NormalizationForm_C ).toCaseFolded ();
        if ( names.contains ( key ) )
            throw Error{ "要打包的项目重名，请先改名。", relative };
        names.insert ( key );
        if ( m.directory )
            pending.push_back ( list.size () );
        list.push_back ( std::move ( m ) );
        return true;
    };
    for ( const auto& path : inputs )
    {
        Member m;
        m.path = path;
#ifdef Q_OS_WIN
        WIN32_FILE_ATTRIBUTE_DATA info{};
        const auto                file = native ( path );
        if ( !GetFileAttributesExW ( reinterpret_cast<LPCWSTR> ( file.utf16 () ), GetFileExInfoStandard, &info ) )
            throw Error{ "无法读取源文件属性。", path };
        identify ( m, info );
#else
        identify ( m );
#endif
        if ( !append ( std::move ( m ), QFileInfo ( path ).fileName () ) )
            return false;
    }
    while ( !pending.empty () )
    {
        const auto index = pending.back ();
        pending.pop_back ();
        const QString base   = list[ index ].path + '/';
        const QString prefix = decodeName ( list[ index ].name );
#ifdef Q_OS_WIN
        const auto       pattern = native ( base + '*' );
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
            Member m;
            m.path = base + name;
            identify ( m, record );
            if ( !append ( std::move ( m ), prefix + name ) )
                return false;
        }
        while ( FindNextFileW ( h, &record ) );
        if ( GetLastError () != ERROR_NO_MORE_FILES )
            throw Error{ "未完整读取源目录。", base };
#else
        const int fd = ::open (
            QFile::encodeName ( list[ index ].path ).constData (),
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
            auto* item = readdir ( dir );
            if ( !item )
            {
                if ( errno )
                    throw Error{ "未完整读取源目录。", base };
                break;
            }
            const auto name = decodeName ( static_cast<const char*> ( item->d_name ) );
            if ( name == "." || name == ".." )
                continue;
            if ( QFile::encodeName ( name ) != item->d_name )
                throw Error{ "源文件名无法无损转换为 UTF-8。", base };
            Member m;
            m.path = base + name;
            identify ( m );
            if ( !append ( std::move ( m ), prefix + name ) )
                return false;
        }
#endif
    }
    return !list.empty ();
}

// A QByteArray resize may round up to the next power of two, even when a
// block already occupies 2 MiB. Bound each reusable allocation in the ring.
void resizeBuffer ( QByteArray& data, qsizetype amount )
{
    constexpr qsizetype unit = 16 * 1024;
    if ( amount > data.capacity () && amount >= unit )
        data.reserve ( ( amount + unit - 1 ) / unit * unit );
    data.resize ( amount );
}

class Input
{
    const Member& item;
#ifdef Q_OS_WIN
    HANDLE file;
    bool   shared = false;
#else
    int file;
#endif
public:
    Input ( const Member& m, bool sharedSources )
        : item ( m )
    {
#ifdef Q_OS_WIN
        const auto path     = native ( m.path );
        const auto openRead = [ &path ] ( DWORD mode )
        {
            return CreateFileW (
                reinterpret_cast<LPCWSTR> ( path.utf16 () ),
                GENERIC_READ,
                mode,
                nullptr,
                OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
                nullptr
            );
        };
        file = openRead ( FILE_SHARE_READ );
        if ( file == INVALID_HANDLE_VALUE && sharedSources && GetLastError () == ERROR_SHARING_VIOLATION )
        {
            // Only relax deny-write for a file already in use. Do not allow
            // replacement/deletion or follow a reparse point while packing.
            file   = openRead ( FILE_SHARE_READ | FILE_SHARE_WRITE );
            shared = true;
        }
        if ( file == INVALID_HANDLE_VALUE )
            throw Error{ "无法读取源文件。", m.path };
#else
        Q_UNUSED ( sharedSources )
        file = ::open ( QFile::encodeName ( m.path ).constData (), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK );
        if ( file < 0 )
            throw Error{ "无法读取源文件。", m.path };
#endif
    }
    Input ( const Input& ) = delete;
    ~Input ()
    {
#ifdef Q_OS_WIN
        CloseHandle ( file );
#else
        ::close ( file );
#endif
    }
    void check () const
    {
#ifdef Q_OS_WIN
        BY_HANDLE_FILE_INFORMATION info{};
        if ( !GetFileInformationByHandle ( file, &info )
             || ( info.dwFileAttributes
                  & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_DIRECTORY ) )
             || ( quint64 ( info.nFileSizeHigh ) << 32 | info.nFileSizeLow ) != item.size
             || ticks ( info.ftLastWriteTime ) != item.modified || ticks ( info.ftCreationTime ) != item.created )
#else
        struct stat info{};
        if ( fstat ( file, &info ) || !S_ISREG ( info.st_mode ) || quint64 ( info.st_size ) != item.size
             || info.st_dev != item.device || info.st_ino != item.inode || info.st_ctim.tv_sec != item.changed.tv_sec
             || info.st_ctim.tv_nsec != item.changed.tv_nsec || ticks ( info.st_mtim ) != item.modified )
#endif
            throw Error{ "源文件已更改，已停止压缩。", item.path };
    }
    void read ( QByteArray& data, int amount ) const
    {
        resizeBuffer ( data, amount );
        if ( !amount )
            return;
#ifdef Q_OS_WIN
        DWORD got = 0;
        if ( !ReadFile ( file, data.data (), DWORD ( amount ), &got, nullptr ) || got != DWORD ( amount ) )
            throw Error{ "无法完整读取源文件。", item.path };
#else
        for ( int at = 0; at < amount; )
        {
            const auto n = ::read ( file, data.data () + at, size_t ( amount - at ) );
            if ( n < 0 && errno == EINTR )
                continue;
            if ( n <= 0 )
                throw Error{ "无法完整读取源文件。", item.path };
            at += int ( n );
        }
#endif
    }
    void finish () const
    {
#ifdef Q_OS_WIN
        if ( !shared )
            return;
#endif
        check ();
    }
};

class Bytes : public QByteArray
{
    template <typename T>
    void le ( T value )
    {
        const auto word = qToLittleEndian ( value );
        append ( reinterpret_cast<const char*> ( &word ), sizeof ( word ) );
    }

public:
    void u16 ( quint16 value )
    {
        le ( value );
    }
    void u32 ( quint32 value )
    {
        le ( value );
    }
    void u64 ( quint64 value )
    {
        le ( value );
    }
};

#ifdef Q_OS_WIN
constexpr quint16 madeBy = 63; // Windows / FAT attributes
#else
constexpr quint16 madeBy = ( 3 << 8 ) | 63; // Unix mode occupies the high word
#endif

// ZIP64 values are present in the order of their corresponding sentinel fields.
// Local headers always reserve both sizes or neither; the offset is central only.
void header ( Bytes& data, const Member& item, bool central, const Pack& settings )
{
    const bool offset    = central && item.start >= UINT32_MAX;
    const int  wideBytes = ( item.wide ? 16 : 0 ) + ( offset ? 8 : 0 );
    const bool times     = central && settings.preserveNtfs;
    const bool unicode   = settings.unicodeExtra
                        && std::any_of (
                          item.name.cbegin (),
                          item.name.cend (),
                          [] ( unsigned char c )
                          {
                              return c >= 128;
                          }
                      );
    auto extra = ( wideBytes ? 4 + wideBytes : 0 ) + ( times ? 36 : 0 ) + ( unicode ? 9 + item.name.size () : 0 );
    if ( extra > UINT16_MAX )
        throw Error{ "ZIP 文件名过长，无法写入 Unicode 扩展字段。", item.path };
    // Never sacrifice names, ZIP64 or timestamps to fit the optional index.
    const bool indexed = central && !item.restart.isEmpty ()
                      && 46 + item.name.size () + extra + item.restart.size () <= UINT16_MAX;
    if ( indexed )
        extra += item.restart.size ();
    data.resize ( 0 );
    data.u32 ( central ? 0x02014b50u : 0x04034b50u );
    if ( central )
        data.u16 ( madeBy );
    data.u16 ( item.wide || item.start >= UINT32_MAX ? 45 : 20 );
    data.u16 ( 0x0800 ); // UTF-8, sizes and CRC are in the local header
    data.u16 ( item.deflate ? 8 : 0 );
    data.u32 ( item.dosTime );
    data.u32 ( item.crc );
    data.u32 ( item.wide ? UINT32_MAX : quint32 ( item.packed ) );
    data.u32 ( item.wide ? UINT32_MAX : quint32 ( item.size ) );
    data.u16 ( quint16 ( item.name.size () ) );
    data.u16 ( quint16 ( extra ) );
    if ( central )
    {
        data.u16 ( 0 ); // comment length
        data.u16 ( 0 ); // disk
        data.u16 ( 0 ); // internal attributes
        data.u32 ( item.attributes );
        data.u32 ( offset ? UINT32_MAX : quint32 ( item.start ) );
    }
    data += item.name;
    if ( wideBytes )
    {
        data.u16 ( 1 );
        data.u16 ( wideBytes );
        if ( item.wide )
        {
            data.u64 ( item.size );
            data.u64 ( item.packed );
        }
        if ( offset )
            data.u64 ( item.start );
    }
    if ( times )
    {
        data.u16 ( 10 );
        data.u16 ( 32 );
        data.u32 ( 0 );
        data.u16 ( 1 );
        data.u16 ( 24 );
        data.u64 ( item.modified );
        data.u64 ( item.accessed );
        data.u64 ( item.created );
    }
    if ( unicode )
    {
        // Info-ZIP Unicode Path v1 binds the UTF-8 path to the exact name
        // bytes in this header, including the trailing slash for a folder.
        data.u16 ( 0x7075 );
        data.u16 ( quint16 ( item.name.size () + 5 ) );
        data.append ( char ( 1 ) );
        data.u32 ( libdeflate_crc32 ( 0, item.name.constData (), size_t ( item.name.size () ) ) );
        data += item.name;
    }
    if ( indexed )
        data += item.restart;
}

void endRecords ( Bytes& data, quint64 count, quint64 begin, quint64 end, bool wide )
{
    data.resize ( 0 );
    const quint64 length = end - begin;
    if ( wide || count >= UINT16_MAX || begin >= UINT32_MAX || length >= UINT32_MAX )
    {
        data.u32 ( 0x06064b50u );
        data.u64 ( 44 );
        data.u16 ( madeBy );
        data.u16 ( 45 );
        data.u32 ( 0 );
        data.u32 ( 0 );
        data.u64 ( count );
        data.u64 ( count );
        data.u64 ( length );
        data.u64 ( begin );
        data.u32 ( 0x07064b50u );
        data.u32 ( 0 );
        data.u64 ( end );
        data.u32 ( 1 );
    }
    data.u32 ( 0x06054b50u );
    data.u32 ( 0 );
    data.u16 ( quint16 ( std::min<quint64> ( count, UINT16_MAX ) ) );
    data.u16 ( quint16 ( std::min<quint64> ( count, UINT16_MAX ) ) );
    data.u32 ( quint32 ( std::min<quint64> ( length, UINT32_MAX ) ) );
    data.u32 ( quint32 ( std::min<quint64> ( begin, UINT32_MAX ) ) );
    data.u16 ( 0 );
}

// One raw stream per worker, reset between independent files or blocks. A
// nonfinal block ends on a byte boundary without BFINAL. Its last 32 KiB
// becomes the next worker's dictionary, not extra bytes in the ZIP member.
class Encoder
{
    z_stream stream{};
    int      level = 0;

public:
    ~Encoder ()
    {
        if ( stream.state )
            deflateEnd ( &stream );
    }
    void run ( int requested, const QByteArray& input, const QByteArray& dictionary, bool last, QByteArray& output )
    {
        if ( level != requested )
        {
            if ( stream.state )
                deflateEnd ( &stream );
            stream = {};
            level  = 0;
            if ( deflateInit2 ( &stream, requested, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY ) != Z_OK )
                throw Error{ "无法初始化 Deflate 编码器。" };
            level = requested;
        }
        else if ( deflateReset ( &stream ) != Z_OK )
            throw Error{ "无法重置 Deflate 编码器。" };
        if ( !dictionary.isEmpty ()
             && deflateSetDictionary (
                    &stream,
                    reinterpret_cast<const Bytef*> ( dictionary.constData () ),
                    uInt ( dictionary.size () )
                ) != Z_OK )
            throw Error{ "无法设置 Deflate 字典。" };
        resizeBuffer ( output, deflateBound ( &stream, uLong ( input.size () ) ) + 32 );
        stream.next_in    = reinterpret_cast<Bytef*> ( const_cast<char*> ( input.constData () ) );
        stream.avail_in   = uInt ( input.size () );
        stream.next_out   = reinterpret_cast<Bytef*> ( output.data () );
        stream.avail_out  = uInt ( output.size () );
        const auto status = deflate ( &stream, last ? Z_FINISH : Z_SYNC_FLUSH );
        if ( status != ( last ? Z_STREAM_END : Z_OK ) || stream.avail_in || !stream.avail_out )
            throw Error{ "Deflate 编码未完整结束。" };
        output.resize ( output.size () - stream.avail_out );
    }
};

// Reuse one independent encoder per worker. Only a complete member may
// switch to Store. A nonfinal chunk always emits a byte-aligned prefix.
class WholeEncoder
{
    const DeflateApi&                                                                api = deflateApi ();
    std::unique_ptr<libdeflate_compressor, decltype ( &libdeflate_free_compressor )> codec{ nullptr, api.release };
    int                                                                              level = 0;

public:
    bool run ( int requested, const QByteArray& input, QByteArray& output, bool automatic, bool last, bool local = false )
    {
        if ( automatic && input.size () <= 2 )
            return false;
        if ( level != requested )
        {
            // A worker may switch between the lazy and local parsers on
            // consecutive chunks. Keep only one regular codec resident.
            codec.reset ();
            codec.reset ( api.allocate ( requested ) );
            if ( !codec )
            {
                level = 0;
                throw Error{ "无法初始化 Deflate 编码器。" };
            }
            level = requested;
        }
        const auto size   = size_t ( input.size () );
        const auto bound  = automatic ? size - 1 : api.bound ( codec.get (), size ) + ( last ? 0 : 6 );
        resizeBuffer ( output, qsizetype ( bound ) );
        const auto encode = last ? api.compress : api.compressSync;
        const auto used   = local ? api.compressLocal ( codec.get (), input.constData (), size, output.data (), bound, last )
                                  : encode ( codec.get (), input.constData (), size, output.data (), bound );
        if ( !used && !automatic )
            throw Error{ "Deflate 编码未完整结束。" };
        output.resize ( qsizetype ( used ) );
        return used != 0;
    }
};

// The first, middle and last windows can all fall inside already packed
// data even when much of the file is compressible. Probe a few interior
// windows before applying the automatic Store shortcut to a whole member.
bool confirmStore ( const Member& item )
{
    constexpr int sample = 16 * 1024;
    QFile file ( item.path );
    if ( !file.open ( QIODevice::ReadOnly ) || file.size () != qint64 ( item.size ) )
        return false;
    const auto& api = deflateApi ();
    std::unique_ptr<libdeflate_compressor, decltype ( api.release )> codec ( api.allocate ( 1 ), api.release );
    if ( !codec )
        return false;
    QByteArray input ( sample, Qt::Uninitialized ), output ( sample * 63 / 64, Qt::Uninitialized );
    for ( int i = 1; i <= 12; ++i )
    {
        if ( !file.seek ( ( file.size () - sample ) / 13 * i ) || file.read ( input.data (), sample ) != sample
             || api.compress ( codec.get (), input.constData (), sample, output.data (), size_t ( output.size () ) ) )
            return false;
    }
    return true;
}

enum class ChunkMode { Normal, Quick, Local, Runs };

// Reuse the sparse byte-pair scan for both choices. A balanced high bit
// with very few runs or zeros is common in already entropy-coded data.
ChunkMode chunkMode ( const QByteArray& input, bool allowLocal )
{
    const auto* p = reinterpret_cast<const unsigned char*> ( input.constData () );
    int high = 0, equal = 0, zero = 0, count = 0, repeated = 0, printable = 0;
    for ( qsizetype i = 1; i < input.size (); i += 19 )
    {
        high += p[ i ] >= 128;
        equal += p[ i ] == p[ i - 1 ];
        zero += p[ i ] == 0;
        repeated += ( p[ i ] != 0 ) & ( p[ i ] == p[ i - 1 ] );
        printable += unsigned ( p[ i ] - 32 ) < 95;
        ++count;
    }
    if ( equal * 100 < count && zero * 120 < count && high * 100 > count * 48 && high * 100 < count * 52 )
        return ChunkMode::Quick;
    // Keep the lazy matcher for long high-bit runs. Varied short
    // fields benefit from the local parser even with frequent repeats.
    if ( printable * 16 < count && high * 10 > 4 * count )
        return ChunkMode::Runs;
    if ( allowLocal && ( high * 10 <= 4 * count || repeated * 28 < count ) )
        return ChunkMode::Local;
    return ChunkMode::Normal;
}

// A USTAR path can use a 155-byte directory prefix and a 100-byte suffix
// without inserting a GNU LongLink member. Never split a UTF-8 character.
int tarPrefix ( const QByteArray& name )
{
    if ( name.size () <= 100 )
        return 0;
    const auto slash = name.lastIndexOf ( '/', std::min<qsizetype> ( 155, name.size () - 2 ) );
    return slash > 0 && name.size () - slash - 1 <= 100 ? int ( slash ) : -1;
}

constexpr quint64 tarEpoch = 116444736000000000ULL;
constexpr quint64 tarMax = ( quint64 ( 1 ) << 33 ) - 1;

bool prepareTarMember ( Member& item, quint64& tarBytes )
{
    // Type '5' already identifies directories; avoid an unnecessary
    // long-name extension when only the final slash would overflow.
    if ( item.directory && tarPrefix ( item.name ) < 0 && item.name.endsWith ( '/' ) )
        item.name.chop ( 1 );
    if ( item.size > tarMax || item.modified < tarEpoch || ( item.modified - tarEpoch ) / 10000000 > tarMax
         || tarPrefix ( item.name ) < 0
#ifndef Q_OS_WIN
         || item.uid > 07777777 || item.gid > 07777777
#endif
    )
        return false;
    tarBytes += 512 + ( ( item.size + 511 ) & ~quint64 ( 511 ) );
    return tarBytes <= quint64 ( INT64_MAX );
}

void tarHeader ( QByteArray& bytes, const Member& m )
{
    bytes.fill ( 0, 512 );
    auto* h = bytes.data ();
    const auto octal = [ h ] ( int pos, int digits, quint64 val )
    {
        while ( digits )
        {
            h[ pos + --digits ] = char ( '0' + ( val & 7 ) );
            val >>= 3;
        }
    };
    const int prefix = tarPrefix ( m.name );
    const int begin = prefix ? prefix + 1 : 0;
    const auto length = m.name.size () - begin;
    if ( prefix < 0 || prefix > 155 || length <= 0 || length > 100 )
        throw Error{ "TAR 文件名无法放入标准文件头。", m.path };
    std::memcpy ( h, m.name.constData () + begin, size_t ( length ) );
    if ( prefix )
        std::memcpy ( h + 345, m.name.constData (), size_t ( prefix ) );
#ifdef Q_OS_WIN
    octal ( 100, 7, m.directory ? 0755 : ( m.attributes & FILE_ATTRIBUTE_READONLY ) ? 0444 : 0644 );
    octal ( 108, 7, 0 );
    octal ( 116, 7, 0 );
#else
    octal ( 100, 7, ( m.attributes >> 16 ) & 07777 );
    octal ( 108, 7, m.uid );
    octal ( 116, 7, m.gid );
#endif
    octal ( 124, 11, m.size );
    octal ( 136, 11, ( m.modified - tarEpoch ) / 10000000 );
    std::memset ( h + 148, ' ', 8 );
    h[ 156 ] = m.directory ? '5' : '0';
    std::memcpy ( h + 257, "ustar\0" "00", 8 );
    octal ( 329, 7, 0 );
    octal ( 337, 7, 0 );
    quint32 sum = 0;
    for ( int i = 0; i < 512; ++i )
        sum += uchar ( h[ i ] );
    octal ( 148, 6, sum );
    h[ 154 ] = 0;
}

struct Job
{
    Member*            item  = nullptr;
    bool               first = true, last = true, deflated = false, restart = false;
    bool               allowLocal = false;
    quint32            crc = 0;
    QByteArray         input, dictionary, output;
    QSemaphore         ready;
    std::exception_ptr error;

    void process ( int level, bool automatic, bool whole, bool sharedSources, bool plain )
    {
        try
        {
            if ( first && last )
            {
                if ( item->directory )
                    input.resize ( 0 );
                else
                {
                    Input file ( *item, sharedSources );
                    file.check ();
                    file.read ( input, int ( item->size ) );
                    file.finish ();
                }
            }
            if ( !plain )
                crc = libdeflate_crc32 ( 0, input.constData (), size_t ( input.size () ) );
            deflated = level > 0 && !item->directory && ( !automatic || !input.isEmpty () );
            if ( deflated && whole )
            {
                thread_local WholeEncoder encoder;
                bool quick = false;
                const bool probe = automatic && level >= 5 && level != 9 && item->size >= 16 * MiB && input.size () >= MiB / 2;
                const auto mode = probe ? chunkMode ( input, allowLocal ) : ChunkMode::Normal;
                if ( mode == ChunkMode::Local )
                    level = 8;
                else if ( mode == ChunkMode::Runs && level == 8 )
                    level = 7;
                else if ( mode == ChunkMode::Quick )
                {
                    thread_local WholeEncoder fast;
                    fast.run ( 1, input, output, false, last );
                    // Random-looking periodic data can still have many matches.
                    // Re-encode a strongly compressible chunk at its normal level.
                    // Skewed byte distributions may have few string matches.
                    // At the highest level, also optimize their Huffman blocks.
                    const int cutoff = level == 12 ? 99 : 90;
                    quick = output.size () * 100 >= input.size () * cutoff;
                }
                if ( !quick )
                    deflated = encoder.run ( level, input, output, automatic && first && last, last, mode == ChunkMode::Local );
            }
            else if ( deflated )
            {
                thread_local Encoder encoder;
                encoder.run ( level, input, dictionary, last, output );
                if ( automatic && first && last && output.size () >= input.size () )
                    deflated = false;
            }
        }
        catch ( ... )
        {
            error = std::current_exception ();
        }
        ready.release ();
    }
};

// Only the caller writes the archive. Blocks finish out of order but leave the
// fixed-size ring in submission order. Small members need no header seeks.
class Writer
{
    QIODevice&             archive;
    const Engine&          engine;
    const Pack&            settings;
    const int              alignment; // ZIP uses headers, TAR and ISO use padded file data.
    quint32                payloadCrc = 0;
    int                    level;
    int                    threads, block, capacity, head = 0, queued = 0;
    bool                   wide = false, whole = false;
    quint64                total, done         = 0;
    int                    percent = -1;
    Bytes                  record;
    QByteArray             outBuf;
    quint64                outPos = 0;
    quint64                segmentStart = 0;
    std::vector<quint32>   lengths;
    std::unique_ptr<Job[]> ring;
    QThreadPool            pool;

    void flushOut ()
    {
        if ( outBuf.isEmpty () )
            return;
        if ( archive.write ( outBuf ) != outBuf.size () )
            throw Error{ "写入压缩包失败。", archive.errorString () };
        outBuf.resize ( 0 );
    }
    void write ( const QByteArray& data )
    {
        if ( data.isEmpty () )
            return;
        if ( alignment == 2048 && settings.verify )
            payloadCrc = libdeflate_crc32 ( payloadCrc, data.constData (), size_t ( data.size () ) );
        const qsizetype cap = alignment ? std::min<qsizetype> ( 4 * MiB, std::max ( 1, engine.memoryMiB ) * qint64 ( MiB ) / 4 )
                                  : 4 * MiB;
        if ( data.size () >= std::min<qsizetype> ( MiB, cap ) )
        {
            // Large completed chunks can go straight from the ring to disk.
            flushOut ();
            if ( archive.write ( data ) != data.size () )
                throw Error{ "写入压缩包失败。", archive.errorString () };
        }
        else
        {
            if ( outBuf.size () + data.size () > cap )
                flushOut ();
            outBuf.append ( data );
        }
        outPos += quint64 ( data.size () );
    }
    void seek ( qint64 position )
    {
        flushOut ();
        if ( !archive.seek ( position ) )
            throw Error{ "无法更新 ZIP 文件头。", archive.errorString () };
        outPos = quint64 ( position );
    }
    void receiveZip ( Job& job )
    {
        auto&       item = *job.item;
        const auto& data = job.deflated ? job.output : job.input;
        if ( job.first )
        {
            lengths.clear ();
            segmentStart = 0;
            if ( settings.forceZip64 )
                wide = item.wide = true;
            item.crc     = job.crc;
            item.deflate = job.deflated;
            item.start   = outPos;
            item.packed  = quint64 ( data.size () );
            header ( record, item, false, settings );
            write ( record );
        }
        else
        {
            item.crc = quint32 ( crc32_combine ( item.crc, job.crc, z_off_t ( job.input.size () ) ) );
            item.packed += quint64 ( data.size () );
        }
        write ( data );
        if ( job.restart )
        {
            lengths.push_back ( quint32 ( item.packed - segmentStart ) );
            segmentStart = item.packed;
        }
        if ( job.last && !job.first )
        {
            if ( !lengths.empty () )
                item.restart = zipRestartExtra ( item.size, item.packed, restartSpan, lengths );
            if ( !item.wide && item.packed >= UINT32_MAX )
                throw Error{ "ZIP 文件长度超出预留范围。", item.path };
            const auto end = outPos;
            seek ( qint64 ( item.start ) );
            header ( record, item, false, settings );
            write ( record );
            seek ( qint64 ( end ) );
        }
    }
    void receive ()
    {
        auto& job = ring[ head ];
        job.ready.acquire ();
        if ( job.error )
            std::rethrow_exception ( job.error );
        checkpoint ( engine );
        auto& item = *job.item;
        if ( alignment )
        {
            if ( job.first && alignment == 512 )
            {
                tarHeader ( record, item );
                write ( record );
            }
            write ( job.input );
            if ( job.last && item.size % alignment )
            {
                record.fill ( 0, alignment - qsizetype ( item.size % alignment ) );
                write ( record );
            }
        }
        else
            receiveZip ( job );
        head = ( head + 1 ) % capacity;
        --queued;
        if ( engine.progress )
        {
            done += quint64 ( job.input.size () ) + job.last;
            const int now = std::min ( 99, int ( double ( done ) * 100 / double ( total ) ) );
            if ( now > percent )
                engine.progress ( percent = now, item.path );
        }
    }
    Job& next ( Member& item )
    {
        checkpoint ( engine );
        if ( queued == capacity )
            receive ();
        auto& job = ring[ ( head + queued ) % capacity ];
        job.item  = &item;
        job.first = job.last = true;
        job.restart = false;
        job.dictionary.resize ( 0 );
        return job;
    }
    void submit ( Job& job, int compression )
    {
        ++queued;
        const bool automatic = settings.skipIncompressible && settings.method.isEmpty ();
        job.allowLocal = level == 5 && compression == 7 && engine.memoryMiB >= 384;
        if ( alignment && !( job.first && job.last ) )
            job.ready.release (); // This span was already read by schedule().
        else if ( threads == 1 )
            job.process ( compression, automatic, whole, engine.sharedSources, alignment != 0 );
        else
            pool.start (
                [ p = &job, compression, automatic, allowWhole = whole, sharedSources = engine.sharedSources, plain = alignment != 0 ]
                {
                    thread_local const WorkerPreference preference;
                    p->process ( compression, automatic, allowWhole, sharedSources, plain );
                }
            );
    }
    void schedule ( Member& item )
    {
        if ( item.size <= quint64 ( block ) )
        {
            submit ( next ( item ), level );
            return;
        }
        Input file ( item, engine.sharedSources );
        file.check ();
        int compression = level;
        int group       = block;
        if ( settings.method.isEmpty () && level && item.size >= 16 * MiB )
        {
            const int ratio = sampleRatio ( item.path, qint64 ( item.size ) );
            if ( ratio >= 100 && settings.skipIncompressible && confirmStore ( item ) )
                compression = 0;
            else if ( whole && level == 5 && threads >= 4 )
                compression = 7;
            else if ( whole && level == 9 )
                // The local cost parser selects shorter Deflate sequences
                // than the level 9 lazy matcher on mixed binary chunks.
                compression = 8;
            else if ( !whole && ratio >= 0 && ratio <= 10 )
                group = std::min ( block, MiB / 2 );
            else if ( !whole && item.size < 128 * MiB )
                group = std::min ( block, MiB );
        }
        if ( compression && whole )
        {
            // Keep restart points aligned while feeding at least one round
            // of work to the pool when a member is shorter than a full wave.
            group = block >= 4 * MiB ? 4 * MiB : block >= 2 * MiB ? 2 * MiB : MiB;
            while ( group > MiB / 2 && item.size < quint64 ( group ) * threads )
                group /= 2;
        }
        const bool index = compression && whole && item.size >= 2 * restartSpan
                        && zipRestartLayout ( item.size, restartSpan, ( item.size - 1 ) / restartSpan );
        // Reserve a wide local header early when the worst-case deflate
        // expansion could cross the classic size limit.
        const quint64 blocks = ( item.size + group - 1 ) / group;
        const quint64 bound  = whole ? libdeflate_deflate_compress_bound ( nullptr, group ) + 6
                                     : compressBound ( uLong ( group ) ) + 32;
        item.wide            = item.size >= UINT32_MAX || ( compression && blocks * bound >= UINT32_MAX );
        wide |= item.wide;
        QByteArray dictionary;
        for ( quint64 pos = 0; pos < item.size; )
        {
            auto& job        = next ( item );
            job.first        = pos == 0;
            job.dictionary   = std::move ( dictionary );
            const int amount = int ( std::min<quint64> ( item.size - pos, group ) );
            file.read ( job.input, amount );
            pos += amount;
            job.last = pos == item.size;
            job.restart = index && !job.last && pos % restartSpan == 0;
            if ( compression && !whole && !job.last )
                dictionary = QByteArray ( job.input.constData () + amount - dictionaryBytes, dictionaryBytes );
            submit ( job, compression );
        }
        file.finish ();
    }

public:
    Writer (
        QIODevice&    file,
        const Engine& owner,
        const Pack&   s,
        int           compression,
        quint64       amount,
        quint64       tasks,
        quint64       largest,
        int           medium
    )
        : archive ( file )
        , engine ( owner )
        , settings ( s )
        , alignment ( s.format == "tar" ? 512 : s.format == "iso" ? 2048 : 0 )
        , level ( compression )
        , total ( amount )
    {
        const int budget = std::clamp ( owner.memoryMiB, 1, 384 );
        const int limit  = s.threads > 0 ? s.threads : !s.independentThreads && owner.threads > 0 ? owner.threads : 24;
        threads          = std::max (
            1,
            std::min (
                { QThread::idealThreadCount (), limit, 32, budget / 2, int ( std::min<quint64> ( tasks, 32 ) ) }
            )
        );
        if ( alignment )
        {
            threads = std::min ( threads, 12 );
            capacity = threads == 1 ? 1 : 2 * threads;
            block = std::min ( 2 * MiB, budget * MiB / ( 2 * capacity ) );
            outBuf.reserve ( std::min ( 4 * MiB, budget * MiB / 4 ) );
            ring = std::make_unique<Job[]> ( capacity );
            pool.setMaxThreadCount ( threads );
            return;
        }
        // Two buffers per slot and two slots per worker. Leave room for
        // dictionaries, zlib state and the small ZIP header scratch space.
        block = std::min ( 2 * MiB, budget * MiB / ( 6 * threads ) );
        if ( largest >= 128 * MiB && ( budget - 4 ) / threads >= 19 )
            block = 4 * MiB;
        // Keep independent medium files intact when multiple such jobs fit.
        // Reserve two input/output pairs and 2 MiB for the worker's codecs.
        if ( medium >= 4 && largest > 2 * MiB && largest <= 8 * MiB )
        {
            const int fit = budget * MiB / ( 4 * int ( largest ) + 2 * MiB );
            if ( fit >= 4 )
            {
                threads = std::min ( { threads, medium, fit } );
                block   = int ( largest );
            }
        }
        whole    = budget / threads >= 6;
        capacity = threads == 1 ? 1 : 2 * threads;
        if ( whole && largest >= 128 * MiB && budget >= 384 && s.method.isEmpty () && ( level == 5 || level == 9 ) )
        {
            // Leave short and long jobs in flight together when a wide
            // processor would otherwise have to wait for the oldest block.
            const bool dense = level == 9;
            if ( dense )
            {
                level = 12;
                threads = std::min ( threads, 20 );
            }
            block = threads >= 12 ? 2 * MiB : 4 * MiB;
            // Reserve scratch space and one codec per worker, then fit
            // complete input/output pairs into the remaining ring budget.
            const int room = ( budget - 4 - ( dense ? 10 : 2 ) * threads ) * MiB;
            capacity = std::min ( 3 * threads, room / ( 2 * block + 65536 ) );
        }
        else if ( whole && largest >= 128 * MiB && block < 4 * MiB )
        {
            const int queueLimit = ( budget - 4 - 2 * threads ) * MiB / ( 8 * MiB + 65536 );
            if ( queueLimit >= threads + ( threads + 1 ) / 2 )
            {
                block = 4 * MiB;
                capacity = std::min ( capacity, queueLimit );
            }
        }
        // More read-ahead hides uneven per-file costs. Each ring slot can
        // retain two buffers as large as the largest independent member.
        if ( threads > 1 && whole && largest && largest <= quint64 ( block ) && tasks >= 8 * quint64 ( threads )
             && amount / tasks <= 16 * 1024 )
        {
            // libdeflate's optimal parser needs just under 9 MiB per worker.
            // Its extra CPU work can overlap file opens on a busy queue.
            const int slot = 2 * ( int ( largest ) + 32768 );
            const int share = ( budget - 4 ) * MiB / threads;
            const bool strong = level >= 5 && s.method.isEmpty () && share >= 10 * MiB + 2 * slot;
            if ( strong )
                level = level == 9 ? 12 : level >= 7 ? 11 : 10;
            else if ( level == 5 && s.method.isEmpty () )
                level = 7;
            const int spare = share - ( strong ? 10 : 2 ) * MiB;
            // A slot's maximum input cannot exceed the sum of all inputs
            // it handles. This also bounds the whole ring for uneven trees.
            const bool fits = 2 * amount + 8 * quint64 ( threads ) * 65536 <= quint64 ( spare ) * threads;
            capacity = threads * ( fits ? 8 : std::clamp ( spare / slot, 2, 8 ) );
        }
        outBuf.reserve ( 4 * MiB );
        ring = std::make_unique<Job[]> ( capacity );
        pool.setMaxThreadCount ( threads );
    }
    ~Writer ()
    {
        pool.clear ();
        pool.waitForDone ();
    }
    quint32 run ( std::vector<Member>& items )
    {
        for ( auto& item : items )
            schedule ( item );
        while ( queued )
            receive ();
        if ( alignment )
        {
            if ( alignment == 512 )
            {
                record.fill ( 0, 1024 );
                write ( record );
            }
            flushOut ();
            return payloadCrc;
        }
        const auto begin = outPos;
        for ( const auto& item : items )
        {
            checkpoint ( engine );
            header ( record, item, true, settings );
            write ( record );
        }
        endRecords ( record, items.size (), begin, outPos, wide );
        write ( record );
        flushOut ();
        return 0;
    }
};
} // namespace

bool writeIso ( const QString& path, const QStringList& inputs, const Pack& settings, Engine& engine )
{
    std::vector<Member> items;
    if ( !collect ( items, inputs, engine, settings ) )
        throw Error{ "无法将源文件无损写入 ISO，请检查文件名或加密属性。" };
    QList<IsoEntry> entries;
    entries.reserve ( qsizetype ( items.size () ) );
    quint64 total = items.size (), tasks = 0;
    for ( const auto& item : items )
    {
        auto name = decodeName ( item.name );
        if ( item.directory )
            name.chop ( 1 );
        auto modified = QDateTime::fromSecsSinceEpoch (
            qint64 ( item.modified / 10000000 ) - qint64 ( tarEpoch / 10000000 ), QTimeZone::UTC
        );
        entries.append ( { name, item.size, modified, item.directory } );
        total += item.size;
        tasks += 1 + item.size / ( 2 * MiB );
    }
    QFile file ( path );
    if ( !file.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
        throw Error{ "无法创建临时光盘映像。", file.errorString () };
    const bool udf = needsUdf ( entries );
    const auto size = udf ? writeUdfHeader ( file, entries, engine ) : writeIsoHeader ( file, entries, engine );
    const auto offset = file.pos ();
    const auto crc = Writer ( file, engine, settings, 0, total, tasks, 0, 0 ).run ( items );
    const auto end = file.pos ();
    if ( udf )
        writeUdfFooter ( file, size );
    if ( !file.flush () || file.size () != size )
        throw Error{ "光盘映像写入不完整。", file.errorString () };
    file.close ();
    if ( file.error () != QFileDevice::NoError )
        throw Error{ "无法关闭光盘映像。", file.errorString () };
    checkpoint ( engine );
    if ( settings.verify )
        verifyIso ( path, entries, offset, end, crc, engine );
    return udf;
}

QByteArray readTarBlock (
    const QStringList& inputs, const Pack& settings, const Engine& engine, qint64 bytes, qint64 limit
)
{
    if ( engine.forceExternal || !engine.tarUtf8 || settings.storeHardLinks || limit < 1024 || bytes < 0 || bytes >= limit )
        return {};
    auto tar = settings;
    tar.format = "tar";
    std::vector<Member> items;
    if ( !collect ( items, inputs, engine, tar ) )
        return {};
    quint64 tarBytes = 1024, payload = 0, tasks = 0;
    for ( auto& item : items )
    {
        if ( !prepareTarMember ( item, tarBytes ) || tarBytes > quint64 ( limit ) )
            return {};
        payload += item.size;
        if ( !item.directory )
            ++tasks;
    }
    if ( payload != quint64 ( bytes ) )
        throw Error{ "源文件已更改，已停止压缩。" };
    checkpoint ( engine );
    QByteArray block ( qsizetype ( tarBytes ), Qt::Uninitialized );
    QBuffer sink ( &block );
    if ( !sink.open ( QIODevice::WriteOnly ) )
        throw Error{ "无法创建 TAR 数据块。", sink.errorString () };
    auto reader = engine;
    reader.progress = {}; // The XZ encoder reports completion of this block.
    Writer ( sink, reader, tar, 0, payload + items.size (), tasks, 0, 0 ).run ( items );
    if ( sink.pos () != qint64 ( tarBytes ) || block.size () != qint64 ( tarBytes ) )
        throw Error{ "TAR 生成不完整。" };
    sink.close ();
    checkpoint ( engine );
    return block;
}

bool writeZipOrTar (
    const QString&     part,
    const QStringList& inputs,
    const Pack&        s,
    const Engine&      engine,
    qint64*            inputBytes
)
{
    const bool tar = s.format == "tar" && engine.tarUtf8 && !s.storeHardLinks;
    if ( engine.forceExternal || ( s.format != "zip" && !tar ) || !s.password.isEmpty () || s.volumeMiB
         || ( !tar && !s.utf8 ) || s.level < 0
         || s.level > 9 || inputs.isEmpty () )
        return false;
    int level = s.level;
    if ( tar || s.method.compare ( "Copy", Qt::CaseInsensitive ) == 0
         || s.method.compare ( "Store", Qt::CaseInsensitive ) == 0 )
        level = 0;
    else if ( !s.method.isEmpty () && ( !level || s.method.compare ( "Deflate", Qt::CaseInsensitive ) != 0 ) )
        return false;

    std::vector<Member> items;
    if ( !collect ( items, inputs, engine, s ) )
        return false;
    quint64 total = items.size (), tasks = 0, largest = 0;
    int     medium = 0;
    quint64 tarBytes = 1024;
    for ( auto& item : items )
    {
        if ( tar && !prepareTarMember ( item, tarBytes ) )
            return false;
        if ( item.size > quint64 ( INT64_MAX ) - total )
            return false;
        total += item.size;
        if ( !item.directory )
        {
            tasks += 1 + item.size / ( 2 * MiB );
            largest = std::max ( largest, item.size );
            medium += item.size > 2 * MiB;
        }
    }
    checkpoint ( engine );
    QFile file ( part );
    if ( !file.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
        throw Error{ "无法创建临时压缩包。", file.errorString () };
#ifdef Q_OS_WIN
    if ( engine.preallocate && level == 0 && total >= 64 * quint64 ( MiB ) )
        reserveOutput ( file, qint64 ( tar ? tarBytes : total ) );
#endif
    auto cleanup = qScopeGuard (
        [ & ]
        {
            file.close ();
            file.remove ();
        }
    );
    {
        Writer writer ( file, engine, s, level, total, tasks, largest, medium );
        writer.run ( items );
    }
    if ( !file.flush () || ( tar && file.size () != qint64 ( tarBytes ) ) )
        throw Error{ "无法完成压缩包写入。", file.errorString () };
    file.close ();
    if ( file.error () != QFileDevice::NoError )
        throw Error{ "无法关闭压缩包。", file.errorString () };
    checkpoint ( engine );
    if ( inputBytes )
        *inputBytes = qint64 ( total - items.size () );
    cleanup.dismiss ();
    return true;
}
} // namespace az::detail
