#include "archive.h"

#include <algorithm>
#include <cstring>
#include <QStringDecoder>
#include <QTimeZone>

namespace az::detail
{
namespace
{
constexpr int sector = 512;

void checkpoint ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}

// The supported fields are at most 12 octal digits. Base-256 sizes and PAX
// metadata go to the original handler as a complete file.
bool octal ( const uchar* p, int width, quint64& value )
{
    int i = 0;
    while ( i < width && p[ i ] == ' ' )
        ++i;
    const auto begin = i;
    value = 0;
    while ( i < width && p[ i ] >= '0' && p[ i ] <= '7' )
        value = value * 8 + p[ i++ ] - '0';
    if ( i == begin )
        return false;
    while ( i < width && ( !p[ i ] || p[ i ] == ' ' ) )
        ++i;
    return i == width;
}

bool field ( const uchar* p, int width, QByteArray& name )
{
    const auto* zero = static_cast<const uchar*> ( std::memchr ( p, 0, width ) );
    if ( zero && !std::all_of ( zero, p + width, [] ( uchar c ) { return c == 0; } ) )
        return false;
    name.append ( reinterpret_cast<const char*> ( p ), zero ? zero - p : width );
    return true;
}

// Scan only the headers when opening. Before extraction, compare all real
// members with the exact mapping the workers will use, including offsets.
bool scan ( const Archive& a, const uchar* data, const Engine& engine, QList<Entry>* out )
{
    const auto zone = QTimeZone::systemTimeZone ();
    QByteArray name, longName;
    qsizetype count = 0;
    qint64 pos = 0;
    while ( pos <= a.size - 2 * sector )
    {
        if ( ( count % 256 ) == 0 )
            checkpoint ( engine );
        const auto* h = data + pos;
        if ( !h[ 0 ] )
        {
            if ( !count || !longName.isEmpty () || a.size - pos > 1024 * 1024 )
                return false;
            if ( !std::all_of ( h, data + a.size, [] ( uchar c ) { return c == 0; } ) )
                return false;
            if ( !out )
                for ( ; count < a.entries.size (); ++count )
                    if ( !a.entries.at ( count ).synthetic )
                        return false;
            return true;
        }
        const bool ustar = !std::memcmp ( h + 257, "ustar\0" "00", 8 );
        if ( !ustar && std::memcmp ( h + 257, "ustar  \0", 8 ) )
            return false;
        const bool folder = h[ 156 ] == '5';
        const bool extended = !ustar && h[ 156 ] == 'L';
        if ( ( !folder && !extended && h[ 156 ] && h[ 156 ] != '0' ) || h[ 157 ] || count >= 1'000'000 )
            return false;
        quint64 sum, size, mode, time;
        if ( !octal ( h + 148, 8, sum ) || !octal ( h + 124, 12, size ) || !octal ( h + 100, 8, mode )
             || !octal ( h + 136, 12, time ) || ( folder && size ) || ( mode & ~0777u ) )
            return false;
        quint32 actual = 8 * 32;
        for ( int j = 0; j < 148; ++j )
            actual += h[ j ];
        for ( int j = 156; j < sector; ++j )
            actual += h[ j ];
        if ( sum != actual )
            return false;
        pos += sector;
        const auto extent = ( size + sector - 1 ) & ~quint64 ( sector - 1 );
        if ( extent > quint64 ( a.size - pos ) )
            return false;
        if ( extended )
        {
            // GNU LongLink supplies the next member's path only. Type K,
            // hard links and sparse entries remain with the original handler.
            if ( !longName.isEmpty () || size < 2 || size > 4 * 32760 || data[ pos + size - 1 ]
                 || std::memchr ( data + pos, 0, size_t ( size - 1 ) )
                 || std::memcmp ( h, "././@LongLink", sizeof ( "././@LongLink" ) ) )
                return false;
            longName = QByteArray ( reinterpret_cast<const char*> ( data + pos ), qsizetype ( size - 1 ) );
            pos += qint64 ( extent );
            continue;
        }
        name.resize ( 0 );
        if ( !longName.isEmpty () )
        {
            if ( ustar )
                return false;
            name.swap ( longName );
        }
        else
        {
            if ( ustar && h[ 345 ] )
            {
                if ( !field ( h + 345, 155, name ) )
                    return false;
                name += '/';
            }
            if ( !field ( h, 100, name ) )
                return false;
        }
        if ( !QByteArrayView ( name ).isValidUtf8 () )
            return false;
        QString path = QStringDecoder ( QStringDecoder::Utf8, QStringConverter::Flag::ConvertInitialBom ) ( name );
        path.replace ( '\\', '/' );
        while ( path.startsWith ( "./" ) )
            path.remove ( 0, 2 );
        if ( folder && path.endsWith ( '/' ) )
            path.chop ( 1 );
        if ( path.isEmpty () || path == "." )
            return false;
        Entry e;
        e.path = std::move ( path );
        e.size = qint64 ( size );
        e.packed = qint64 ( extent );
        e.folder = folder;
        e.dataOffset = quint64 ( pos );
        e.modifiedMs = qint64 ( time ) * 1000;
#ifdef Q_OS_LINUX
        if ( ( folder && mode != 0755 ) || ( !folder && ( mode & ~0044u ) != 0600 ) )
            return false;
        if ( !folder )
        {
            e.tarPermissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
            if ( mode & 0040 )
                e.tarPermissions |= QFileDevice::ReadGroup;
            if ( mode & 0004 )
                e.tarPermissions |= QFileDevice::ReadOther;
        }
#else
        if ( !( mode & 0200 ) )
            return false;
#endif
        if ( out )
        {
            e.attributes = folder ? "D" : "A";
            if ( !out->isEmpty () && out->last ().modifiedMs == e.modifiedMs )
                e.modified = out->last ().modified;
            else
                e.modified = QDateTime::fromMSecsSinceEpoch ( e.modifiedMs, zone ).toString (
                    QStringLiteral ( "yyyy-MM-dd HH:mm:ss" )
                );
            out->append ( std::move ( e ) );
        }
        else
        {
            if ( count >= a.entries.size () )
                return false;
            const auto& old = a.entries.at ( count );
            if ( old.synthetic || old.link || old.encrypted || old.deflated || old.path != e.path
                 || old.folder != folder || old.dataOffset != e.dataOffset || old.modifiedMs != e.modifiedMs
#ifdef Q_OS_LINUX
                 || old.tarPermissions != e.tarPermissions
#endif
                 || ( !folder && ( old.size != e.size || old.packed != e.packed ) ) )
                return false;
        }
        ++count;
        pos += qint64 ( extent );
    }
    return false;
}
} // namespace

bool readPlainTar ( Archive& a, const QString& path, const Engine& engine )
{
    const QFileInfo info ( path );
    if ( !info.isFile () || linked ( info ) )
        return false;
    a.path = info.absoluteFilePath ();
    a.size = info.size ();
    a.modified = info.lastModified ();
    QFile file ( a.path );
    if ( a.size < 3 * sector || a.size % sector || quint64 ( a.size ) > PTRDIFF_MAX
         || !file.open ( QIODevice::ReadOnly ) || file.size () != a.size )
        return false;
    const auto* data = file.map ( 0, a.size );
    if ( !data || !scan ( a, data, engine, &a.entries ) )
        return false;
    a.nativeTar = true;
    a.format = QStringLiteral ( "tar" );
    unchanged ( a );
    return true;
}

void verifyPlainTar ( const Archive& a, const Engine& engine, const uchar* data )
{
    QFile file ( a.path );
    if ( !data )
    {
        if ( !file.open ( QIODevice::ReadOnly | QIODevice::Unbuffered ) || file.size () != a.size )
            throw Error{ "无法读取 TAR 文件。", a.path };
        data = file.map ( 0, a.size );
    }
    if ( !data || !scan ( a, data, engine, nullptr ) )
        throw Error{ "TAR 文件头、条目范围或校验和已更改。", a.path };
    if ( !file.isOpen () )
        return;
    // TAR has no payload CRC. A requested test still has to surface disk
    // read errors, including errors outside the file's header sectors.
    QByteArray buffer ( 1024 * 1024, Qt::Uninitialized );
    int previous = -1;
    for ( qint64 left = a.size; left; )
    {
        checkpoint ( engine );
        const auto n = std::min<qint64> ( left, buffer.size () );
        if ( file.read ( buffer.data (), n ) != n )
            throw Error{ "无法完整读取 TAR 文件。", a.path };
        left -= n;
        const int percent = int ( 100.0 * double ( a.size - left ) / double ( a.size ) );
        if ( engine.progress && percent != previous )
            engine.progress ( previous = percent, a.name () );
    }
}
} // namespace az::detail
