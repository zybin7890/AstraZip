// Read-only ASAR (Chromium Pickle) and UUEncode. No runtime or external file lookup.
#include "archive.h"

#include <algorithm>
#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>

namespace az
{
struct ExtraIndex
{
    struct Integrity
    {
        QByteArray        hash;
        qint64            blockSize = 0;
        QList<QByteArray> blocks;
    };
    QHash<int, Integrity> checks;
};

namespace detail
{
namespace
{
using Hash             = QCryptographicHash;
constexpr int maxItems = 1'000'000;
void          check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
}
[[noreturn]] void invalidAsar ()
{
    throw Error{ "ASAR 目录、文件范围或摘要格式无效。" };
}
[[noreturn]] void invalidUu ()
{
    throw Error{ "UUEncode 文件头、编码行或结束标记无效。" };
}

QByteArray sha256 ( const QJsonValue& value )
{
    const auto hex = value.toString ().toLatin1 ();
    if ( hex.size () != 64
         || !std::all_of (
             hex.cbegin (),
             hex.cend (),
             [] ( char c )
             {
                 return ( c >= '0' && c <= '9' ) || ( c >= 'a' && c <= 'f' ) || ( c >= 'A' && c <= 'F' );
             }
         ) )
        invalidAsar ();
    return QByteArray::fromHex ( hex );
}

ExtraIndex::Integrity integrity ( const QJsonObject& obj, qint64 size )
{
    if ( obj.value ( "algorithm" ).toString () != "SHA256" )
        invalidAsar ();
    ExtraIndex::Integrity info{ sha256 ( obj.value ( "hash" ) ) };
    if ( obj.contains ( "blocks" ) || obj.contains ( "blockSize" ) )
    {
        info.blockSize = obj.value ( "blockSize" ).toInteger ( -1 );
        if ( info.blockSize <= 0 || !obj.value ( "blocks" ).isArray () )
            invalidAsar ();
        const auto   blocks = obj.value ( "blocks" ).toArray ();
        const qint64 count  = size ? 1 + ( size - 1 ) / info.blockSize : 0;
        if ( blocks.size () != count && !( size == 0 && blocks.size () == 1 ) )
            invalidAsar ();
        for ( const auto& v : blocks )
            info.blocks.append ( sha256 ( v ) );
    }
    return info;
}

// Qt keeps only the last occurrence of duplicate JSON keys. Count the property
// separators outside strings and compare with the parsed tree before indexing.
qsizetype properties ( const QJsonValue& value )
{
    qsizetype count = 0;
    if ( value.isObject () )
    {
        const auto obj = value.toObject ();
        count          = obj.size ();
        for ( const auto& v : obj )
            count += properties ( v );
    }
    else if ( value.isArray () )
    {
        const auto array = value.toArray ();
        for ( const auto& v : array )
            count += properties ( v );
    }
    return count;
}

void readAsar ( QFile& file, Archive& a, ExtraIndex& index, const Engine& engine )
{
    // A Pickle containing the length of a second Pickle, whose UTF-8 string
    // is padded to four bytes. Member offsets are relative to the data area.
    const auto prefix = file.read ( 16 );
    if ( prefix.size () != 16 )
        invalidAsar ();
    auto word = [ & ] ( int pos )
    {
        return qFromLittleEndian<quint32> ( prefix.constData () + pos );
    };
    const qint64 length = word ( 12 ), rounded = ( length + 3 ) & ~qint64 ( 3 );
    const qint64 start = 16 + rounded;
    if ( word ( 0 ) != 4 || word ( 4 ) != rounded + 8 || word ( 8 ) != rounded + 4 || length > 64 * 1024 * 1024
         || start > a.size )
        invalidAsar ();
    const auto json = file.read ( length );
    if ( json.size () != length || !json.isValidUtf8 () )
        invalidAsar ();
    const auto doc = QJsonDocument::fromJson ( json );
    if ( !doc.isObject () || !doc.object ().value ( "files" ).isObject () )
        invalidAsar ();
    bool      quoted = false;
    qsizetype keys   = 0;
    for ( qsizetype i = 0; i < json.size (); ++i )
    {
        if ( quoted && json.at ( i ) == '\\' )
            ++i;
        else if ( json.at ( i ) == '"' )
            quoted = !quoted;
        else if ( !quoted && json.at ( i ) == ':' )
            ++keys;
    }
    if ( keys != properties ( doc.object () ) )
        invalidAsar ();
    auto visit = [ & ] ( auto&& self, const QJsonObject& files, const QString& prefixPath ) -> void
    {
        for ( auto it = files.constBegin (); it != files.constEnd (); ++it )
        {
            check ( engine );
            if ( a.entries.size () >= maxItems || !it.value ().isObject () )
                invalidAsar ();
            const auto name = it.key ();
            const auto node = it.value ().toObject ();
            Entry      e;
            e.path = prefixPath + name;
            if ( name.contains ( '/' ) || !validPath ( name ) || !validPath ( e.path ) )
                throw Error{ "ASAR 路径不安全。", e.path };
            if ( node.contains ( "link" ) || ( node.contains ( "unpacked" ) && !node.value ( "unpacked" ).isBool () )
                 || node.value ( "unpacked" ).toBool () )
                throw Error{ "不支持 ASAR 链接或依赖外部文件的条目。", e.path };
            if ( node.contains ( "files" ) )
            {
                if ( !node.value ( "files" ).isObject () || node.contains ( "size" ) || node.contains ( "offset" ) )
                    invalidAsar ();
                e.folder     = true;
                e.attributes = "D";
                a.entries.append ( e );
                self ( self, node.value ( "files" ).toObject (), e.path + '/' );
                continue;
            }
            const auto    text   = node.value ( "offset" ).toString ();
            bool          ok     = false;
            const quint64 offset = text.toULongLong ( &ok, 10 );
            e.size               = node.value ( "size" ).toInteger ( -1 );
            if ( !ok
                 || !std::all_of (
                     text.cbegin (),
                     text.cend (),
                     [] ( QChar c )
                     {
                         return c >= '0' && c <= '9';
                     }
                 )
                 || e.size < 0 || e.size > 9'007'199'254'740'991LL || offset > quint64 ( a.size - start )
                 || quint64 ( e.size ) > quint64 ( a.size - start ) - offset )
                invalidAsar ();
            e.dataOffset = quint64 ( start ) + offset;
            e.packed     = e.size;
            e.method     = "Store";
            if ( node.contains ( "integrity" ) )
                index.checks.insert (
                    int ( a.entries.size () ),
                    integrity ( node.value ( "integrity" ).toObject (), e.size )
                );
            a.entries.append ( std::move ( e ) );
        }
    };
    visit ( visit, doc.object ().value ( "files" ).toObject (), {} );
    a.format = "asar";
    a.method = "Store";
}

QByteArray readLine ( QFile& file )
{
    auto line = file.readLine ( 8194 );
    if ( line.isEmpty () || line.size () > 8192 || line.contains ( '\0' ) )
        invalidUu ();
    if ( line.endsWith ( '\n' ) )
        line.chop ( 1 );
    if ( line.endsWith ( '\r' ) )
        line.chop ( 1 );
    return line;
}

// A space and a grave accent both represent a zero sextet. Do not trim
// whitespace from encoded lines, including the zero-length terminator.
int sextet ( char c )
{
    if ( c < ' ' || c > 96 )
        invalidUu ();
    return ( c - ' ' ) & 63;
}

template <class Consume>
qint64 readBody ( QFile& file, bool base64, const Engine& engine, Consume consume )
{
    QByteArray bytes;
    bytes.reserve ( 72 * 1024 );
    qint64 total  = 0;
    bool   padded = false;
    for ( ;; )
    {
        check ( engine );
        const auto line = readLine ( file );
        if ( base64 )
        {
            if ( line == "====" )
                break;
            if ( padded || line.isEmpty () || line.size () % 4 )
                invalidUu ();
            const auto data = QByteArray::fromBase64 ( line, QByteArray::AbortOnBase64DecodingErrors );
            if ( data.toBase64 () != line )
                invalidUu ();
            padded = line.endsWith ( '=' );
            bytes += data;
        }
        else
        {
            if ( line.isEmpty () )
                invalidUu ();
            int left = sextet ( line.front () );
            if ( line.size () != 1 + ( ( left + 2 ) / 3 ) * 4 )
                invalidUu ();
            if ( !left )
            {
                if ( readLine ( file ) != "end" )
                    invalidUu ();
                break;
            }
            for ( int i = 1; left > 0; i += 4, left -= 3 )
            {
                const int n = ( sextet ( line[ i ] ) << 18 ) | ( sextet ( line[ i + 1 ] ) << 12 )
                            | ( sextet ( line[ i + 2 ] ) << 6 ) | sextet ( line[ i + 3 ] );
                bytes.append ( char ( n >> 16 ) );
                if ( left > 1 )
                    bytes.append ( char ( n >> 8 ) );
                if ( left > 2 )
                    bytes.append ( char ( n ) );
            }
        }
        if ( bytes.size () >= 64 * 1024 )
        {
            consume ( bytes );
            total += bytes.size ();
            bytes.resize ( 0 );
        }
    }
    if ( !bytes.isEmpty () )
        consume ( bytes );
    return total + bytes.size ();
}

void readUu ( QFile& file, Archive& a, const Engine& engine )
{
    while ( !file.atEnd () )
    {
        check ( engine );
        const auto header = readLine ( file );
        const bool base64 = header.startsWith ( "begin-base64 " );
        if ( !base64 && !header.startsWith ( "begin " ) )
            continue; // optional mail text
        const int  first = base64 ? 13 : 6;
        const auto end   = header.indexOf ( ' ', first );
        if ( end - first < 3 || end - first > 4 || a.entries.size () >= maxItems )
            invalidUu ();
        for ( auto i = first; i < end; ++i )
            if ( header[ i ] < '0' || header[ i ] > '7' )
                invalidUu ();
        const auto name = header.mid ( end + 1 );
        if ( !name.isValidUtf8 () )
            invalidUu ();
        Entry e;
        e.path = QString::fromUtf8 ( name );
        if ( !validPath ( e.path ) )
            throw Error{ "UUEncode 文件名不安全。", e.path };
        e.method     = base64 ? "Base64" : "UUEncode";
        e.dataOffset = quint64 ( file.pos () );
        e.size       = readBody (
            file,
            base64,
            engine,
            [] ( QByteArrayView )
            {
            }
        );
        e.packed = file.pos () - qint64 ( e.dataOffset );
        a.entries.append ( std::move ( e ) );
    }
    if ( a.entries.isEmpty () || file.error () != QFileDevice::NoError )
        invalidUu ();
    a.format = "uue";
    a.method = "UUEncode";
}

template <class Consume>
void copyAsar (
    QFile&                       file,
    const Entry&                 entry,
    const ExtraIndex::Integrity* info,
    const Engine&                engine,
    Consume                      consume
)
{
    Hash      whole ( Hash::Sha256 ), block ( Hash::Sha256 );
    qint64    left = entry.size, used = 0;
    qsizetype number = 0;
    auto      fail   = [ & ]
    {
        throw Error{ "ASAR 文件 SHA-256 校验失败。", entry.path };
    };
    while ( left )
    {
        check ( engine );
        qint64 n = std::min<qint64> ( left, 256 * 1024 );
        if ( info && info->blockSize )
            n = std::min ( n, info->blockSize - used );
        const auto bytes = file.read ( n );
        if ( bytes.size () != n )
            invalidAsar ();
        left -= n;
        if ( info )
        {
            whole.addData ( bytes );
            if ( info->blockSize )
            {
                block.addData ( bytes );
                used += n;
                if ( !left || used == info->blockSize )
                {
                    if ( block.result () != info->blocks.at ( number++ ) )
                        fail ();
                    block.reset ();
                    used = 0;
                }
            }
        }
        consume ( bytes );
    }
    if ( info
         && ( whole.result () != info->hash
              || ( !entry.size && !info->blocks.isEmpty () && block.result () != info->blocks.first () ) ) )
        fail ();
}
} // namespace

bool readExtra ( Archive& a, const Engine& engine )
{
    const auto suffix = QFileInfo ( a.path ).suffix ().toLower ();
    if ( suffix != "asar" && suffix != "uue" && suffix != "uu" )
        return false;
    QFile file ( a.path );
    if ( !file.open ( QIODevice::ReadOnly ) || file.size () != a.size )
        throw Error{ "无法读取归档。", a.path };
    auto index = std::make_shared<ExtraIndex> ();
    if ( suffix == "asar" )
        readAsar ( file, a, *index, engine );
    else
        readUu ( file, a, engine );
    check ( engine );
    unchanged ( a );
    a.extra = std::move ( index );
    return true;
}

QByteArray processExtra (
    const Archive&    a,
    const Engine&     engine,
    const QList<int>& selection,
    const QString&    stage,
    bool              preview
)
{
    QFile source ( a.path );
    if ( !source.open ( QIODevice::ReadOnly ) || source.size () != a.size )
        throw Error{ "无法读取归档。", a.path };
    QBuffer buffer;
    if ( preview
         && ( selection.size () != 1 || a.entries.at ( selection.front () ).size > Engine::previewLimit
              || !buffer.open ( QIODevice::WriteOnly ) ) )
        throw Error{ "无法预览指定文件。" };
    qint64 total = selection.isEmpty () ? a.unpacked : 0, done = 0;
    for ( int i : selection )
        if ( !a.entries.at ( i ).folder )
            total += a.entries.at ( i ).size;
    int        percent = -1;
    const auto count   = selection.isEmpty () ? a.entries.size () : selection.size ();
    for ( int n = 0; n < count; ++n )
    {
        check ( engine );
        const int   i = selection.isEmpty () ? n : selection.at ( n );
        const auto& e = a.entries.at ( i );
        QFile       out;
        QIODevice*  sink = preview ? &buffer : nullptr;
        if ( !stage.isEmpty () )
        {
            const auto path = QDir ( stage ).filePath ( e.path );
            ensureDirectory ( e.folder ? path : QFileInfo ( path ).absolutePath () );
            if ( !e.folder )
            {
                out.setFileName ( path );
                if ( !out.open ( QIODevice::NewOnly | QIODevice::WriteOnly ) )
                    throw Error{ "无法创建暂存文件。", e.path };
                sink = &out;
            }
        }
        if ( e.folder )
            continue;
        if ( !source.seek ( qint64 ( e.dataOffset ) ) )
            throw Error{ "无法定位文件数据。", e.path };
        qint64 left    = e.size;
        auto   consume = [ & ] ( QByteArrayView bytes )
        {
            if ( bytes.size () > left )
                throw Error{ "归档数据长度不符。", e.path };
            if ( sink && sink->write ( bytes.data (), bytes.size () ) != bytes.size () )
                throw Error{ "写入暂存文件失败。", e.path };
            left -= bytes.size ();
            done += bytes.size ();
            const int value = total ? int ( 100.0 * done / total ) : 100;
            if ( engine.progress && value != percent )
                engine.progress ( percent = value, e.path );
        };
        if ( a.format == "asar" )
        {
            const auto& checks = a.extra->checks;
            const auto  it     = checks.constFind ( i );
            copyAsar ( source, e, it == checks.cend () ? nullptr : &it.value (), engine, consume );
        }
        else
        {
            readBody ( source, e.method == "Base64", engine, consume );
        }
        if ( left || source.pos () - qint64 ( e.dataOffset ) != e.packed || source.error () != QFileDevice::NoError )
            throw Error{ "归档数据长度不符。", e.path };
        if ( out.isOpen () )
        {
            if ( !out.flush () || out.size () != e.size )
                throw Error{ "写入暂存文件失败。", e.path };
            out.close ();
            if ( out.error () != QFileDevice::NoError )
                throw Error{ "保存文件失败。", e.path };
        }
    }
    check ( engine );
    unchanged ( a );
    return buffer.data ();
}
} // namespace detail
} // namespace az
