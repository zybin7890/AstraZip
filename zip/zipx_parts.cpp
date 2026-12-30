#include "zipx_parts.h"

#include "archive.h"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <mutex>
#include <QCryptographicHash>
#include <QDirIterator>
#include <QFile>
#include <QMutex>
#include <QTemporaryDir>
#include <QtEndian>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace az::detail
{
namespace
{
constexpr int  maxParts    = 65535;
constexpr auto firstSuffix = ".zipx.001";

void check ( const Engine* engine )
{
    if ( engine && engine->cancelled && engine->cancelled () )
        throw Error{ "已取消。", {}, Error::Cancelled };
}
[[noreturn]] void changed ( const QString& path )
{
    throw Error{ "分卷文件已被修改、占用或移动，请重新打开。", path };
}
[[noreturn]] void badSet ()
{
    throw Error{ "ZIPX 分卷名称、大小或目录不完整，无法安全回写。" };
}

bool plainDirectory ( QString folder )
{
    for ( ;; )
    {
        QFileInfo info ( folder );
        if ( !info.isDir () || linked ( info ) )
            return false;
        auto parent = info.absolutePath ();
        if ( parent == folder )
            return true;
        folder = parent;
    }
}

// Capture identity and change time in addition to size and modification time.
// A replacement with backdated LastWriteTime must not pass as the original.
struct Stamp
{
    quint64 volume = 0, id = 0, size = 0, modified = 0, changed = 0;
    bool    operator== ( const Stamp& ) const = default;
    bool    movedFrom ( const Stamp& old ) const
    {
        return volume == old.volume && id == old.id && size == old.size && modified == old.modified;
    }
};
Stamp snapshot ( const QString& path )
{
    const QFileInfo info ( path );
    if ( !info.isFile () || linked ( info ) )
        changed ( path );
#ifdef Q_OS_WIN
    const auto native = QDir::toNativeSeparators ( path ).toStdWString ();
    HANDLE     handle = CreateFileW (
        native.c_str (),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr
    );
    if ( handle == INVALID_HANDLE_VALUE )
        changed ( path );
    BY_HANDLE_FILE_INFORMATION stat{};
    FILE_BASIC_INFO            basic{};
    bool                       valid = GetFileInformationByHandle ( handle, &stat )
                                    && GetFileInformationByHandleEx ( handle, FileBasicInfo, &basic, sizeof ( basic ) );
    CloseHandle ( handle );
    if ( !valid || stat.nNumberOfLinks != 1
         || ( stat.dwFileAttributes & ( FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY ) ) )
        changed ( path );
    return {
        stat.dwVolumeSerialNumber,
        ( quint64 ( stat.nFileIndexHigh ) << 32 ) | stat.nFileIndexLow,
        ( quint64 ( stat.nFileSizeHigh ) << 32 ) | stat.nFileSizeLow,
        quint64 ( basic.LastWriteTime.QuadPart ),
        quint64 ( basic.ChangeTime.QuadPart )
    };
#else
    struct stat stat{};
    if ( ::lstat ( QFile::encodeName ( path ).constData (), &stat ) != 0 || !S_ISREG ( stat.st_mode )
         || stat.st_nlink != 1 || stat.st_size < 0 )
        changed ( path );
    auto ns = [] ( timespec time )
    {
        return quint64 ( time.tv_sec ) * 1'000'000'000 + time.tv_nsec;
    };
    return {
        quint64 ( stat.st_dev ),
        quint64 ( stat.st_ino ),
        quint64 ( stat.st_size ),
        ns ( stat.st_mtim ),
        ns ( stat.st_ctim )
    };
#endif
}

bool moveNew ( const QString& source, const QString& destination )
{
    // No copy/delete fallback across filesystems. Never overwrite a path that
    // appeared after the directory scan, even during error recovery.
#ifdef Q_OS_WIN
    return MoveFileExW (
        QDir::toNativeSeparators ( source ).toStdWString ().c_str (),
        QDir::toNativeSeparators ( destination ).toStdWString ().c_str (),
        MOVEFILE_WRITE_THROUGH
    );
#elif defined( Q_OS_LINUX )
    return ::renameat2 (
               AT_FDCWD,
               QFile::encodeName ( source ).constData (),
               AT_FDCWD,
               QFile::encodeName ( destination ).constData (),
               RENAME_NOREPLACE
           )
        == 0;
#else
    return false;
#endif
}

struct Piece
{
    QString    path;
    Stamp      original;
    QByteArray digest;
};
struct Set
{
    QString      root, prefix;
    bool         raw = false;
    QList<Piece> pieces;
    qint64       limit = 0;

    QString target ( int i, int total ) const
    {
        if ( !raw && i == total - 1 )
            return pieces.constLast ().path;
        const int original = int ( pieces.size () ) - ( raw ? 0 : 1 );
        if ( i < original )
            return pieces.at ( i ).path;
        return root + '/' + prefix + QString::number ( i + 1 ).rightJustified ( raw ? 3 : 2, '0' );
    }
    QString entry () const
    {
        return raw ? pieces.constFirst ().path : pieces.constLast ().path;
    }
};

// Look for gaps, extra tails and case aliases. Do not interpolate an archive
// filename into a wildcard: brackets and other glob characters are literal.
QList<QString> numbered ( const QString& folder, const QString& prefix, bool raw )
{
    QHash<int, QString> paths;
    QDirIterator        it ( folder, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System );
    while ( it.hasNext () )
    {
        it.next ();
        const auto name = it.fileName ();
        if ( !name.startsWith ( prefix, Qt::CaseInsensitive ) )
            continue;
        const auto suffix = name.mid ( prefix.size () );
        if ( suffix.isEmpty ()
             || !std::all_of (
                 suffix.cbegin (),
                 suffix.cend (),
                 [] ( QChar ch )
                 {
                     return ch >= '0' && ch <= '9';
                 }
             ) )
            continue;
        bool ok = false;
        int  n  = suffix.toInt ( &ok );
        if ( !ok || n < 1 || n > maxParts || paths.contains ( n )
             || suffix != QString::number ( n ).rightJustified ( raw ? 3 : 2, '0' ) )
            badSet ();
        paths.insert ( n, it.filePath () );
    }
    QList<QString> result;
    for ( int i = 1; i <= paths.size (); ++i )
    {
        if ( !paths.contains ( i ) )
            badSet ();
        result.append ( paths.value ( i ) );
    }
    return result;
}
QString lastPath ( const QFileInfo& from )
{
    if ( from.suffix ().compare ( "zipx", Qt::CaseInsensitive ) != 0
         && from.suffix ().compare ( "z01", Qt::CaseInsensitive ) != 0 )
        return {};
    const auto   wanted = from.completeBaseName () + ".zipx";
    QString      found;
    QDirIterator it ( from.absolutePath (), QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System );
    while ( it.hasNext () )
    {
        it.next ();
        if ( it.fileName ().compare ( wanted.chopped ( 1 ), Qt::CaseInsensitive ) == 0 )
            return {};
        if ( it.fileName ().compare ( wanted, Qt::CaseInsensitive ) == 0 )
        {
            if ( !found.isEmpty () )
                badSet ();
            found = it.filePath ();
        }
    }
    return found;
}

QByteArray at ( QFile& file, qint64 offset, qint64 length )
{
    if ( offset < 0 || length < 0 || length > 256 * 1024 || !file.seek ( offset ) )
        badSet ();
    auto data = file.read ( length );
    if ( data.size () != length )
        badSet ();
    return data;
}
void put ( QFile& file, QByteArrayView data )
{
    if ( file.write ( data.data (), data.size () ) != data.size () )
        throw Error{ "无法写入分卷，请检查可用空间。", file.errorString () };
}
void finish ( QFile& out )
{
    if ( !out.flush () )
        throw Error{ "无法写入分卷，请检查可用空间。", out.errorString () };
    out.close ();
}

QByteArray transfer ( QFile& in, QFile* out, qint64 length, const Engine* engine, int skip = 0, bool collect = true )
{
    QCryptographicHash hash ( QCryptographicHash::Sha256 );
    QByteArray         bytes ( std::min<qint64> ( length, 1024 * 1024 ), Qt::Uninitialized );
    while ( length > 0 )
    {
        check ( engine );
        auto n = std::min<qint64> ( length, bytes.size () );
        if ( in.read ( bytes.data (), n ) != n )
            changed ( in.fileName () );
        if ( collect )
            hash.addData ( QByteArrayView ( bytes.constData (), n ) );
        if ( skip > n )
            badSet ();
        if ( out )
            put ( *out, QByteArrayView ( bytes.constData () + skip, n - skip ) );
        skip = 0;
        length -= n;
    }
    return collect ? hash.result () : QByteArray{};
}
QByteArray readPiece ( const Piece& piece, QFile* out, const Engine* engine, int skip = 0, bool collect = true )
{
    if ( snapshot ( piece.path ) != piece.original )
        changed ( piece.path );
    QFile in ( piece.path );
    if ( !in.open ( QIODevice::ReadOnly ) )
        changed ( piece.path );
    auto digest = transfer ( in, out, in.size (), engine, skip, collect );
    if ( snapshot ( piece.path ) != piece.original || ( !piece.digest.isEmpty () && digest != piece.digest ) )
        changed ( piece.path );
    return digest;
}

template <typename T>
T field ( const QByteArray& bytes, int pos )
{
    if ( pos < 0 || pos + qsizetype ( sizeof ( T ) ) > bytes.size () )
        badSet ();
    return qFromLittleEndian<T> ( bytes.constData () + pos );
}
template <typename T>
void change ( QByteArray& bytes, int pos, quint64 value )
{
    if ( pos < 0 || pos + qsizetype ( sizeof ( T ) ) > bytes.size () || value > std::numeric_limits<T>::max () )
        badSet ();
    qToLittleEndian ( T ( value ), bytes.data () + pos );
}
using U16 = quint16;
using U32 = quint32;
using U64 = quint64;
struct End
{
    int        disk = 0, first = 0;
    qint64     offset = 0, position = 0, bytes = 0;
    int        records = 0, here = 0;
    QByteArray tail;
};

End ending ( const QString& last, bool split = true )
{
    QFile f ( last );
    if ( !f.open ( QIODevice::ReadOnly ) )
        badSet ();
    const auto size    = f.size ();
    auto       trailer = at ( f, std::max<qint64> ( 0, size - 65633 ), std::min<qint64> ( size, 65633 ) );
    int        e       = int ( trailer.size () ) - 22;
    while (
        e >= 0
        && ( field<U32> ( trailer, e ) != 0x06054b50 || field<U16> ( trailer, e + 20 ) != trailer.size () - e - 22 )
    )
        --e;
    if ( e < 0 )
        badSet ();
    const bool wide = e >= 76 && field<U32> ( trailer, e - 20 ) == 0x07064b50;
    if ( wide && ( field<U32> ( trailer, e - 76 ) != 0x06064b50 || field<U64> ( trailer, e - 72 ) != 44 ) )
        badSet ();
    QByteArray tail       = trailer.mid ( e - ( wide ? 76 : 0 ) );
    auto       fieldValue = [ & ] ( int small, int large, int width ) -> quint64
    {
        quint64 classic = width == 2 ? field<U16> ( trailer, e + small ) : field<U32> ( trailer, e + small );
        if ( !wide )
            return classic;
        quint64 ext = large < 24 ? field<U32> ( tail, large ) : field<U64> ( tail, large );
        if ( classic != ext && classic != ( width == 2 ? UINT16_MAX : UINT32_MAX ) )
            badSet ();
        return ext;
    };
    const auto disk = fieldValue ( 4, 16, 2 ), first = fieldValue ( 6, 20, 2 ), here = fieldValue ( 8, 24, 2 ),
               records = fieldValue ( 10, 32, 2 ), bytes = fieldValue ( 12, 40, 4 ), offset = fieldValue ( 16, 48, 4 );
    if ( ( disk != 0 ) != split || disk >= maxParts || first > disk || ( !records && ( split || bytes || offset ) )
         || records > 1'000'000 || here > records || bytes < records * 46 || bytes > INT64_MAX || offset > INT64_MAX )
        badSet ();
    const auto pos = size - tail.size ();
    if ( wide
         && ( field<U32> ( tail, 60 ) != disk || field<U64> ( tail, 64 ) != quint64 ( pos )
              || field<U32> ( tail, 72 ) != disk + 1 ) )
        badSet ();
    return {
        int ( disk ),
        int ( first ),
        qint64 ( offset ),
        pos,
        qint64 ( bytes ),
        int ( records ),
        int ( here ),
        tail
    };
}

Set describe ( const QString& path, int count )
{
    const QFileInfo info ( path );
    const bool      raw  = path.endsWith ( firstSuffix, Qt::CaseInsensitive );
    const auto      root = info.absolutePath ();
    if ( count < 1 || count > maxParts || !plainDirectory ( root ) || !QFileInfo ( root ).isReadable ()
         || !validPath ( info.fileName () ) )
        badSet ();
    const auto prefix = raw ? info.fileName ().chopped ( 3 ) : info.completeBaseName () + ".z";
    auto       names  = numbered ( root, prefix, raw );
    if ( !raw )
    {
        auto actual = lastPath ( info );
        if ( actual.isEmpty () || names.isEmpty () )
            badSet ();
        names.append ( actual );
    }
    if ( names.size () != count )
        badSet ();
    Set    parts{ root, prefix, raw, {} };
    qint64 total = 0;
    for ( const auto& name : names )
    {
        auto stamp = snapshot ( name );
        if ( !stamp.size || stamp.size > quint64 ( INT64_MAX - total ) )
            badSet ();
        total += qint64 ( stamp.size );
        parts.pieces.append ( Piece{ name, stamp, {} } );
    }
    for ( int i = 0; i < names.size () - 1; ++i )
    {
        qint64 n = qint64 ( parts.pieces.at ( i ).original.size );
        if ( raw && i && n != parts.limit )
            badSet ();
        parts.limit = std::max ( parts.limit, n );
    }
    if ( names.size () == 1 )
        parts.limit = total;
    if ( raw && parts.pieces.constLast ().original.size > quint64 ( parts.limit ) )
        badSet ();
    if ( info.absoluteFilePath () != parts.entry () && ( raw || info.absoluteFilePath () != names.front () ) )
    {
#ifdef Q_OS_WIN
        if ( info.absoluteFilePath ().compare ( parts.entry (), Qt::CaseInsensitive ) != 0
             && ( raw || info.absoluteFilePath ().compare ( names.front (), Qt::CaseInsensitive ) != 0 ) )
#endif
            badSet ();
    }
    return parts;
}

class Reader
{
    const Set& disks;
    QFile      input;
    int        current = -1;

public:
    explicit Reader ( const Set& disks )
        : disks ( disks )
    {
    }
    QByteArray read ( int disk, qint64 pos, qint64 length )
    {
        if ( disk < 0 || disk >= disks.pieces.size () || pos < 0 || length < 0 )
            badSet ();
        const auto& piece = disks.pieces.at ( disk );
        if ( pos > qint64 ( piece.original.size ) - length )
            badSet ();
        if ( current != disk )
        {
            input.close ();
            input.setFileName ( piece.path );
            if ( !input.open ( QIODevice::ReadOnly ) )
                badSet ();
            current = disk;
        }
        return at ( input, pos, length );
    }
};

// Convert disk-relative offsets to ordinary ZIP offsets. This edits directory
// fields only. Compressed, encrypted and descriptor bytes pass through verbatim.
void layout ( const Set& parts, const End& end, QFile* output, const Engine* engine )
{
    const auto& pieces = parts.pieces;
    if ( parts.raw || end.disk + 1 != pieces.size () )
        badSet ();
    Reader cd ( parts ), local ( parts );
    if ( local.read ( 0, 0, 4 ) != "PK\x07\x08" )
        badSet ();
    QList<qint64> base;
    qint64        size = -4;
    for ( const auto& piece : pieces )
    {
        base.append ( size );
        size += qint64 ( piece.original.size );
    }
    if ( end.offset >= qint64 ( pieces.at ( end.first ).original.size ) )
        badSet ();
    const qint64 start = base.at ( end.first ) + end.offset, stop = base.at ( end.disk ) + end.position;
    if ( start <= 0 || stop - start != end.bytes || ( output && output->size () != size ) )
        badSet ();

    int    disk = end.first;
    qint64 pos = end.offset, previous = -1;
    int    lastCount = 0;
    for ( int item = 0; item < end.records; ++item )
    {
        check ( engine );
        if ( disk < end.disk && pos == qint64 ( pieces.at ( disk ).original.size ) )
        {
            ++disk;
            pos = 0;
        }
        const auto header = cd.read ( disk, pos, 46 );
        if ( field<U32> ( header, 0 ) != 0x02014b50 )
            badSet ();
        const int names = field<U16> ( header, 28 ), extra = field<U16> ( header, 30 ),
                  length = 46 + names + extra + field<U16> ( header, 32 );
        auto      record = cd.read ( disk, pos, length );
        int       origin = field<U16> ( header, 34 );
        quint64   offset = field<U32> ( header, 42 ), packed = field<U32> ( header, 20 );
        int       wideOffset = -1, wideDisk = -1;
        if ( origin == UINT16_MAX || offset == UINT32_MAX || packed == UINT32_MAX )
        {
            const int limit = 46 + names + extra;
            bool      seen  = false;
            for ( int p = 46 + names; p < limit; )
            {
                const int n    = field<U16> ( record, p + 2 );
                const int next = p + 4 + n;
                if ( next > limit )
                    badSet ();
                if ( field<U16> ( record, p ) == 1 )
                {
                    if ( seen )
                        badSet ();
                    seen  = true;
                    int x = p + 4 + ( field<U32> ( header, 24 ) == UINT32_MAX ? 8 : 0 );
                    if ( packed == UINT32_MAX )
                    {
                        packed = field<U64> ( record, x );
                        x += 8;
                    }
                    if ( offset == UINT32_MAX )
                    {
                        wideOffset = x;
                        offset     = field<U64> ( record, x );
                        x += 8;
                    }
                    if ( origin == UINT16_MAX )
                    {
                        wideDisk          = x;
                        const auto disk32 = field<U32> ( record, x );
                        if ( disk32 >= maxParts )
                            badSet ();
                        origin = int ( disk32 );
                        x += 4;
                    }
                    if ( x != next )
                        badSet ();
                }
                p = next;
            }
            if ( !seen )
                badSet ();
        }
        if ( origin > disk || offset >= pieces.at ( origin ).original.size )
            badSet ();
        const auto address = base.at ( origin ) + qint64 ( offset );
        if ( address <= previous || ( !item && address != 0 ) || address >= start )
            badSet ();
        const auto head = local.read ( origin, qint64 ( offset ), 30 );
        if ( field<U32> ( head, 0 ) != 0x04034b50 || field<U16> ( head, 26 ) != names
             || field<U16> ( head, 6 ) != field<U16> ( header, 8 )
             || field<U16> ( head, 8 ) != field<U16> ( header, 10 )
             || local.read ( origin, qint64 ( offset ) + 30, names ) != record.mid ( 46, names ) )
            badSet ();
        const auto headerLength = 30 + names + field<U16> ( head, 28 );
        if ( quint64 ( headerLength ) > pieces.at ( origin ).original.size - offset || start - address < headerLength
             || packed > quint64 ( start - address - headerLength ) )
            badSet ();
        previous = address + headerLength + qint64 ( packed ) - 1;
        if ( output )
        {
            if ( wideOffset >= 0 )
                change<U64> ( record, wideOffset, address );
            else
            {
                if ( address >= UINT32_MAX )
                    badSet ();
                change<U32> ( record, 42, address );
            }
            if ( wideDisk >= 0 )
                change<U32> ( record, wideDisk, 0 );
            else
                change<U16> ( record, 34, 0 );
            if ( !output->seek ( base.at ( disk ) + pos ) )
                badSet ();
            put ( *output, record );
        }
        pos += length;
        if ( disk == end.disk )
            ++lastCount;
    }
    if ( base.at ( disk ) + pos != stop || end.here != lastCount )
        badSet ();
    if ( !output )
        return;
    auto       tail = end.tail;
    const bool wide = field<U32> ( tail, 0 ) == 0x06064b50;
    const int  e    = wide ? 76 : 0;
    if ( wide )
    {
        change<U32> ( tail, 16, 0 );
        change<U32> ( tail, 20, 0 );
        change<U64> ( tail, 24, end.records );
        change<U64> ( tail, 48, start );
        change<U32> ( tail, 60, 0 );
        change<U64> ( tail, 64, stop );
        change<U32> ( tail, 72, 1 );
    }
    else if ( start >= UINT32_MAX )
        badSet ();
    change<U16> ( tail, e + 4, 0 );
    change<U16> ( tail, e + 6, 0 );
    change<U16> ( tail, e + 8, std::min ( end.records, int ( UINT16_MAX ) ) );
    change<U32> ( tail, e + 16, std::min<quint64> ( quint64 ( start ), UINT32_MAX ) );
    if ( !output->seek ( stop ) )
        badSet ();
    put ( *output, tail );
}

void confirm ( const Set& parts )
{
    const auto now = describe ( parts.entry (), int ( parts.pieces.size () ) );
    for ( int i = 0; i < parts.pieces.size (); ++i )
    {
        const auto& file = parts.pieces.at ( i );
        if ( file.path != now.pieces.at ( i ).path || file.original != now.pieces.at ( i ).original )
            changed ( file.path );
    }
}
void requireScratch ( const Set& parts, const QString& single, const QString& readRoot = {} )
{
    const QFileInfo file ( single ), parent ( file.absolutePath () );
    if ( !file.isAbsolute () || file.absoluteFilePath () != single || !validPath ( file.fileName () )
         || parent.absoluteFilePath () == parts.root
         || ( parent.absolutePath () != parts.root && ( readRoot.isEmpty () || parent.absolutePath () != readRoot ) )
         || !plainDirectory ( parent.absoluteFilePath () ) || linked ( file ) )
        badSet ();
}
QList<QByteArray> assemble ( const Set& parts, const QString& single, const Engine& engine, bool collect )
{
    check ( &engine );
    // Only a read-only normalization may use the configured scratch root.
    // An edit's work file must still live on the source volume.
    const auto readRoot = collect ? QString{} : QFileInfo ( scratchTemplate ( engine.temporaryRoot ) ).absolutePath ();
    requireScratch ( parts, single, readRoot );
    confirm ( parts );
    QFile output ( single );
    if ( !output.open ( QIODevice::ReadWrite | QIODevice::NewOnly ) )
        throw Error{ "无法创建 ZIPX 合卷副本。", single };
    QList<QByteArray> digests;
    try
    {
        for ( int i = 0; i < parts.pieces.size (); ++i )
        {
            auto hash = readPiece ( parts.pieces.at ( i ), &output, &engine, ( !parts.raw && !i ) ? 4 : 0, collect );
            if ( collect )
                digests.append ( hash );
        }
        if ( !parts.raw )
            layout ( parts, ending ( parts.entry () ), &output, &engine );
        finish ( output );
        confirm ( parts );
        return digests;
    }
    catch ( ... )
    {
        output.remove ();
        throw;
    }
}
std::unique_lock<QMutex> lockFor ( QMutex& lock )
{
    std::unique_lock guard ( lock, std::try_to_lock );
    if ( !guard.owns_lock () )
        throw Error{ "该分卷正在更新，请稍后重试。" };
    return guard;
}
struct Pending
{
    QString      first;
    QList<Piece> volumes;
};
} // namespace

ZipxInput zipxInput ( const QString& path, bool decodeNames, const Engine& engine )
{
    if ( decodeNames && path.endsWith ( firstSuffix, Qt::CaseInsensitive ) )
    {
        const QFileInfo entry ( path );
        const auto      names = numbered ( entry.absolutePath (), entry.fileName ().chopped ( 3 ), true );
        if ( names.isEmpty () )
            badSet ();
        return { path, int ( names.size () ), {} };
    }
    if ( !path.endsWith ( ".zipx", Qt::CaseInsensitive ) && !path.endsWith ( ".z01", Qt::CaseInsensitive ) )
        return {};
    Set parts;
    try
    {
        if ( !plainDirectory ( QFileInfo ( path ).absolutePath () ) )
            return {};
        const auto last = path.endsWith ( ".zipx", Qt::CaseInsensitive ) ? path : lastPath ( QFileInfo ( path ) );
        if ( last.isEmpty () || linked ( QFileInfo ( last ) ) || !QFileInfo ( last ).isFile () )
            return {};
        auto end = ending ( last );
        parts    = describe ( path, end.disk + 1 );
        if ( decodeNames )
            return { parts.entry (), int ( parts.pieces.size () ), {} };
        layout ( parts, end, nullptr, &engine );
    }
    catch ( const Error& error )
    {
        if ( error.type == Error::Cancelled )
            throw;
        return {};
    }
    auto dir = std::make_shared<QTemporaryDir> ( scratchTemplate ( engine.temporaryRoot ) );
    if ( !dir->isValid () )
        throw Error{ "无法准备 ZIPX 分卷读取目录。", dir->errorString () };
    for ( int i = 0; i < parts.pieces.size (); ++i )
    {
        auto  name = i == parts.pieces.size () - 1 ? QString ( "part.zip" )
                                                   : QString ( "part.z%1" ).arg ( i + 1, 2, 10, QChar ( '0' ) );
        QFile out ( dir->filePath ( name ) );
        if ( !out.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
            badSet ();
        readPiece ( parts.pieces.at ( i ), &out, &engine, 0, false );
        finish ( out );
    }
    confirm ( parts );
    return { parts.entry (), int ( parts.pieces.size () ), std::move ( dir ) };
}

struct ZipxParts::State
{
    Set               source;
    bool              ready = false;
    QMutex            operation;
    QString           joined;
    QList<QByteArray> digests;
    Pending           staged;
};

ZipxParts::ZipxParts ( const Archive& archive )
{
    if ( archive.format != "zip"
         || !(
             archive.path.endsWith ( firstSuffix, Qt::CaseInsensitive )
             || archive.path.endsWith ( ".zipx", Qt::CaseInsensitive )
             || archive.path.endsWith ( ".z01", Qt::CaseInsensitive )
         ) )
        return;
    try
    {
        auto  record = std::make_shared<State> ();
        auto& source = record->source;
        source       = describe ( archive.path, archive.volumes );
        if ( !source.raw && ending ( source.entry () ).disk + 1 != archive.volumes )
            badSet ();
        const QFileInfo entry ( archive.path );
        if ( entry.size () != archive.size || entry.lastModified () != archive.modified )
            changed ( archive.path );
        record->ready = QFileInfo ( source.root ).isWritable ()
                     && ( source.raw || ( source.limit >= 65536 && source.limit <= UINT32_MAX ) )
                     && std::all_of (
                         source.pieces.cbegin (),
                         source.pieces.cend (),
                         [] ( const Piece& file )
                         {
                             return QFileInfo ( file.path ).isWritable ();
                         }
                     );
        state = std::move ( record );
    }
    catch ( const Error& )
    {
        // Listing and preview remain available if this set cannot be edited.
    }
}

bool ZipxParts::writable () const
{
    return state && state->ready;
}

void ZipxParts::unchanged () const
{
    if ( state )
        confirm ( state->source );
}

void ZipxParts::readSingle ( const QString& single, const Engine& engine ) const
{
    if ( !state )
        badSet ();
    auto guard = lockFor ( state->operation );
    assemble ( state->source, single, engine, false );
}
void ZipxParts::join ( const QString& single, const Engine& engine ) const
{
    if ( !writable () )
        badSet ();
    auto guard     = lockFor ( state->operation );
    state->digests = assemble ( state->source, single, engine, true );
    state->staged  = {};
    state->joined  = single;
}
QString ZipxParts::stage ( const QString& single, const Engine& engine ) const
{
    if ( !writable () )
        badSet ();
    auto guard = lockFor ( state->operation );
    if ( state->joined != single )
        badSet ();
    state->staged = {};
    check ( &engine );
    unchanged ();
    const auto& parts = state->source;
    requireScratch ( parts, single );
    const auto before = snapshot ( single );
    const auto end    = ending ( single, false );
    if ( end.offset > end.position || end.position - end.offset != end.bytes || end.records != end.here )
        badSet ();
    QTemporaryDir dir ( QFileInfo ( single ).absolutePath () + "/parts-XXXXXX" );
    if ( !dir.isValid () )
        throw Error{ "无法准备 ZIPX 分卷回写目录。", dir.errorString () };
    Pending next;
    auto    remember = [ & ] ( const QString& path, const QByteArray& expected = QByteArray () )
    {
        // PKWARE uses the last volume as its entry point. Keep its metadata
        // attached to that role even when the number of volumes changes.
        const auto i      = next.volumes.size ();
        const bool last   = !parts.raw && path == dir.filePath ( "part.zip" );
        const auto origin = last || i >= parts.pieces.size () ? parts.entry () : parts.pieces.at ( i ).path;
        if ( engine.copyZone )
            copyOrigin ( origin, path );
#ifndef Q_OS_WIN
        const auto perms = QFileInfo ( origin ).permissions ();
        if ( !QFile::setPermissions ( path, perms ) )
            throw Error{ "无法保留分卷文件权限。", path };
#endif
        Piece piece{ path, snapshot ( path ), expected };
        if ( piece.digest.isEmpty () )
            piece.digest = readPiece ( piece, nullptr, &engine );
        next.volumes.append ( piece );
    };
    if ( parts.raw )
    {
        QFile in ( single );
        if ( !in.open ( QIODevice::ReadOnly ) )
            badSet ();
        const qint64 count = ( in.size () - 1 ) / parts.limit + 1;
        if ( count < 1 || count > maxParts )
            badSet ();
        for ( int i = 0; i < count; ++i )
        {
            const auto target = parts.target ( i, int ( count ) );
            QFile      out ( dir.filePath ( QFileInfo ( target ).fileName () ) );
            if ( !out.open ( QIODevice::WriteOnly | QIODevice::NewOnly ) )
                throw Error{ "无法创建 ZIPX 分卷。", out.errorString () };
            auto digest = transfer ( in, &out, std::min ( parts.limit, in.size () - in.pos () ), &engine );
            finish ( out );
            remember ( out.fileName (), digest );
        }
        next.first = next.volumes.constFirst ().path;
    }
    else
    {
        auto files = splitZip ( single, dir.filePath ( "part" ), parts.limit, engine );
        if ( files.size () == 1 )
        {
            const auto last = dir.filePath ( "part.zip" );
            if ( !QFile::copy ( single, last ) )
                badSet ();
            files = { last };
        }
        for ( const auto& path : files )
            remember ( path );
        next.first = files.constLast ();
    }
    if ( snapshot ( single ) != before )
        changed ( single );
    check ( &engine );
    unchanged ();
    state->staged = std::move ( next );
    // The caller's sibling QTemporaryDir owns all staged files until commit.
    dir.setAutoRemove ( false );
    return state->staged.first;
}

void ZipxParts::commit ( const QString& stagedFirst, const Engine& engine ) const
{
    if ( !writable () )
        badSet ();
    auto        guard = lockFor ( state->operation );
    const auto& parts = state->source;
    const auto& next  = state->staged;
    if ( next.first.isEmpty () || next.first != stagedFirst
         || !plainDirectory ( QFileInfo ( stagedFirst ).absolutePath () ) )
        badSet ();
    requireScratch ( parts, state->joined );
    unchanged ();
    const int oldCount = int ( parts.pieces.size () ), newCount = int ( next.volumes.size () );
    if ( oldCount != state->digests.size () || newCount < 1 )
        badSet ();
    auto checkStage = [ & ]
    {
        QDir folder ( QFileInfo ( stagedFirst ).absolutePath () );
        if ( folder.entryList ( QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System ).size ()
             != newCount )
            changed ( stagedFirst );
    };
    checkStage ();
    for ( int i = 0; i < oldCount; ++i )
    {
        const auto& old = parts.pieces.at ( i );
        if ( !QFileInfo ( old.path ).isWritable () || readPiece ( old, nullptr, &engine ) != state->digests.at ( i ) )
            changed ( old.path );
    }
    for ( const auto& staged : next.volumes )
        readPiece ( staged, nullptr, &engine );
    check ( &engine );
    unchanged ();
    checkStage ();
    QTemporaryDir backup ( parts.root + "/.astrazip-backup-XXXXXX" );
    if ( !backup.isValid () )
        throw Error{ "无法创建分卷备份目录。", backup.errorString () };

    struct Move
    {
        QString from, to;
        Stamp   expected;
    };
    QList<Move> steps;
    steps.reserve ( oldCount + newCount );
    // Withdraw the entry point first, publish it last. Keep old tails in the
    // recovery directory until every new name is in place and checked.
    for ( int n = 0; n < oldCount; ++n )
    {
        const auto& old = parts.pieces.at ( parts.raw ? n : oldCount - 1 - n );
        steps.append ( Move{ old.path, backup.filePath ( QFileInfo ( old.path ).fileName () ), old.original } );
    }
    for ( int n = 0; n < newCount; ++n )
    {
        const int   i      = parts.raw ? newCount - 1 - n : n;
        const auto& staged = next.volumes.at ( i );
        steps.append ( Move{ staged.path, parts.target ( i, newCount ), staged.original } );
    }
    int done = 0;
    backup.setAutoRemove ( false );
    try
    {
        for ( const auto& step : std::as_const ( steps ) )
        {
            check ( &engine );
            if ( snapshot ( step.from ) != step.expected || !moveNew ( step.from, step.to ) )
                changed ( step.from );
            ++done;
            if ( !snapshot ( step.to ).movedFrom ( step.expected ) )
                changed ( step.to );
        }
        check ( &engine );
        const auto names = numbered ( parts.root, parts.prefix, parts.raw );
        if ( names.size () != newCount - ( parts.raw ? 0 : 1 ) )
            badSet ();
        for ( int i = 0; i < newCount; ++i )
        {
            if ( !snapshot ( parts.target ( i, newCount ) ).movedFrom ( next.volumes.at ( i ).original ) )
                changed ( next.volumes.at ( i ).path );
        }
    }
    catch ( ... )
    {
        bool restored = true;
        while ( done > 0 )
        {
            const auto& step = steps.at ( --done );
            try
            {
                if ( !snapshot ( step.to ).movedFrom ( step.expected ) || !moveNew ( step.to, step.from ) )
                    restored = false;
            }
            catch ( ... )
            {
                restored = false;
            }
        }
        if ( !restored )
            throw Error{ "未能完整恢复分卷。已保留原始分卷备份，请勿继续修改。", backup.path () };
        backup.setAutoRemove ( true );
        throw;
    }
    backup.setAutoRemove ( true );
    state->staged = {};
    state->joined.clear ();
}
} // namespace az::detail
