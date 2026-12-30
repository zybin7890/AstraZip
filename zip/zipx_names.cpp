#include "zipx_names.h"

#include "archive.h"
#include "zip_index.h"

#include <algorithm>
#include <libdeflate.h>
#include <QFile>
#include <QSaveFile>
#include <QSet>
#include <QtEndian>
#include <vector>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <iconv.h>
#endif

namespace az::detail
{
namespace
{
constexpr quint16 efs = 0x0800;
[[noreturn]] void bad ()
{
    throw Error{ "无法完整保留 ZIP 文件名或目录信息，已停止操作。" };
}
void check ( const Engine& engine )
{
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消。", {}, Error::Cancelled };
}
quint16 u16 ( const uchar* p )
{
    return qFromLittleEndian<quint16> ( p );
}
quint32 u32 ( const uchar* p )
{
    return qFromLittleEndian<quint32> ( p );
}
quint64 u64 ( const uchar* p )
{
    return qFromLittleEndian<quint64> ( p );
}
void put16 ( char* p, quint16 v )
{
    qToLittleEndian ( v, p );
}
void put32 ( char* p, quint32 v )
{
    qToLittleEndian ( v, p );
}
void put64 ( char* p, quint64 v )
{
    qToLittleEndian ( v, p );
}

#ifndef Q_OS_WIN
QByteArray convert ( QByteArrayView data, int cp, bool encode )
{
    const auto encoding = "CP" + QByteArray::number ( cp );
    iconv_t cd = encode ? iconv_open ( encoding.constData (), "UTF-8" ) : iconv_open ( "UTF-8", encoding.constData () );
    if ( cd == (iconv_t) -1 )
        throw Error{ "此系统不支持所选 ZIP 文件名编码。", QString::number ( cp ) };
    QByteArray out ( data.size () * 4 + 8, Qt::Uninitialized );
    char*      from = const_cast<char*> ( data.data () );
    char*      to   = out.data ();
    size_t     left = data.size (), room = out.size ();
    const bool ok =
        iconv ( cd, &from, &left, &to, &room ) == 0 && !left && iconv ( cd, nullptr, nullptr, &to, &room ) == 0;
    iconv_close ( cd );
    return ok ? out.first ( out.size () - qsizetype ( room ) ) : QByteArray{};
}
#endif

// Return UTF-8 bytes. Do not treat the trailing byte of a DBCS character as a slash.
QByteArray decode ( QByteArrayView data, int cp )
{
    if ( cp == 65001 )
        return data.isValidUtf8 () ? data.toByteArray () : QByteArray{};
#ifdef Q_OS_WIN
    QString    text ( data.size (), Qt::Uninitialized );
    const auto n = MultiByteToWideChar (
        cp,
        MB_ERR_INVALID_CHARS,
        data.data (),
        int ( data.size () ),
        reinterpret_cast<wchar_t*> ( text.data () ),
        int ( text.size () )
    );
    return n > 0 ? text.first ( n ).toUtf8 () : QByteArray{};
#else
    return convert ( data, cp, false );
#endif
}
QByteArray encode ( QByteArrayView utf8, int cp )
{
    if ( cp == 65001 )
        return utf8.toByteArray ();
#ifdef Q_OS_WIN
    auto       text = QString::fromUtf8 ( utf8 );
    QByteArray bytes ( text.size () * 2 + 2, Qt::Uninitialized );
    BOOL       fallback = FALSE;
    const auto n        = WideCharToMultiByte (
        cp,
        WC_NO_BEST_FIT_CHARS,
        reinterpret_cast<const wchar_t*> ( text.constData () ),
        int ( text.size () ),
        bytes.data (),
        int ( bytes.size () ),
        nullptr,
        &fallback
    );
    if ( n <= 0 || fallback )
        return {};
    bytes.resize ( n );
#else
    const auto bytes = convert ( utf8, cp, true );
#endif
    // Best-fit conversions and non-invertible aliases cannot silently rename an entry.
    return !bytes.isEmpty () && decode ( bytes, cp ) == utf8 ? bytes : QByteArray{};
}

struct Metadata
{
    QByteArray localPath, centralPath, comment, localOpaque, centralOpaque;
    int        localSlot, centralSlot;
};
struct SavedName
{
    QByteArray                      bytes;
    bool                            utf8;
    std::shared_ptr<const Metadata> metadata;
};
struct Member
{
    quint64   local, central, packed, rewritten = 0;
    SavedName output;
};

// Parse a local or central header. Keep all extras except Unicode Path in
// their original order. The latter contains a CRC of the encoded path and
// must travel with that specific name, never with a subsequent rename.
struct Header
{
    const uchar*   p;
    int            fixed;
    quint16        flags;
    QByteArrayView raw, comment;
    QByteArray     extras, unicode, opaque;
    int            pathSlot = 0;
    int            wideAt   = -1;
    quint64        local = 0, packed = 0;
    qsizetype      bytes = 0;

    Header ( const uchar* data, quint64 pos, quint64 limit, bool central )
        : fixed ( central ? 46 : 30 )
    {
        if ( pos > limit || limit - pos < quint64 ( fixed ) )
            bad ();
        p = data + pos;
        if ( u32 ( p ) != ( central ? 0x02014b50 : 0x04034b50 ) )
            bad ();
        flags = u16 ( p + ( central ? 8 : 6 ) );
        if ( flags & 0x2000 )
            bad (); // Masked filenames require a different directory format.
        const int n = u16 ( p + ( central ? 28 : 26 ) ), x = u16 ( p + ( central ? 30 : 28 ) ),
                  c = central ? u16 ( p + 32 ) : 0;
        bytes       = fixed + n + x + c;
        if ( !n || quint64 ( bytes ) > limit - pos )
            bad ();
        raw     = { reinterpret_cast<const char*> ( p + fixed ), n };
        comment = { raw.data () + n + x, c };
        if ( central )
        {
            if ( u16 ( p + 34 ) )
                bad ();
            local  = u32 ( p + 42 );
            packed = u32 ( p + 20 );
        }
        const auto extra = p + fixed + n;
        bool       wide  = false;
        for ( int i = 0; i < x; )
        {
            if ( x - i < 4 )
                bad ();
            const int kind = u16 ( extra + i ), length = u16 ( extra + i + 2 ), total = length + 4;
            if ( total > x - i )
                bad ();
            const auto field = extra + i;
            if ( central && kind == 1 )
            {
                if ( wide )
                    bad ();
                wide = true;
                // APPNOTE 4.5.3. A ZIP64 value is present only for a sentinel field.
                int at = 4;
                if ( u32 ( p + 24 ) == UINT32_MAX )
                    at += 8;
                if ( u32 ( p + 20 ) == UINT32_MAX )
                {
                    if ( at + 8 > total )
                        bad ();
                    packed = u64 ( field + at );
                    at += 8;
                }
                if ( u32 ( p + 42 ) == UINT32_MAX )
                {
                    if ( at + 8 > total || wideAt != -1 )
                        bad ();
                    wideAt = int ( extras.size () ) + at;
                    local  = u64 ( field + at );
                    at += 8;
                }
                if ( at > total )
                    bad ();
            }
            if ( kind == 0x7075 )
            {
                if ( !unicode.isEmpty () )
                    bad ();
                unicode = QByteArray ( reinterpret_cast<const char*> ( field ), total );
            }
            else
            {
                if ( unicode.isEmpty () )
                    ++pathSlot;
                extras.append ( reinterpret_cast<const char*> ( field ), total );
                // 7-Zip regenerates ZIP64 sizes and timestamps during a document
                // update. Treat other fields as opaque, never silently lose them.
                if ( kind != 1 && kind != 0x000a && kind != 0x5455 )
                    opaque.append ( reinterpret_cast<const char*> ( field ), total );
            }
            i += total;
        }
        if ( central && !wide
             && ( u32 ( p + 42 ) == UINT32_MAX || u32 ( p + 20 ) == UINT32_MAX || u32 ( p + 24 ) == UINT32_MAX ) )
            bad ();
    }

    QByteArray path () const
    {
        if ( unicode.size () < 9 || unicode.at ( 4 ) != 1
             || qFromLittleEndian<quint32> ( unicode.constData () + 5 )
                    != libdeflate_crc32 ( 0, raw.data (), raw.size () ) )
            return {};
        QByteArray value = unicode.sliced ( 9 );
        if ( value.isEmpty () || !value.isValidUtf8 () )
            bad ();
        return value;
    }

    QByteArray make ( const SavedName& entry, quint64 offset = 0 )
    {
        const bool central = fixed == 46;
        if ( central && wideAt >= 0 )
            put64 ( extras.data () + wideAt, offset );
        QByteArrayView note = comment;
        if ( entry.metadata )
        {
            const auto& meta = *entry.metadata;
            const auto& path = central ? meta.centralPath : meta.localPath;
            if ( central )
                note = meta.comment;
            if ( !path.isEmpty () )
            {
                // The editor may have regenerated variable-size fields. Insert
                // only at the original field ordinal, never at a stale byte offset.
                int       remaining = central ? meta.centralSlot : meta.localSlot;
                qsizetype at        = 0;
                while ( remaining-- > 0 && at < extras.size () )
                    at += 4 + qFromLittleEndian<quint16> ( extras.constData () + at + 2 );
                extras.insert ( at, path );
            }
        }
        if ( entry.bytes.isEmpty () || entry.bytes.size () > UINT16_MAX || extras.size () > UINT16_MAX )
            bad ();
        QByteArray out ( reinterpret_cast<const char*> ( p ), fixed );
        auto       start = out.data ();
        put16 ( start + ( central ? 8 : 6 ), quint16 ( ( flags & ~efs ) | ( entry.utf8 ? efs : 0 ) ) );
        put16 ( start + ( central ? 28 : 26 ), quint16 ( entry.bytes.size () ) );
        put16 ( start + ( central ? 30 : 28 ), quint16 ( extras.size () ) );
        if ( central && wideAt < 0 )
        {
            if ( offset >= UINT32_MAX )
                bad ();
            put32 ( start + 42, quint32 ( offset ) );
        }
        if ( central )
            put16 ( start + 32, quint16 ( note.size () ) );
        return out.append ( entry.bytes ).append ( extras ).append ( note );
    }
};

QByteArray logicalName ( const Header& central, const Header& local, int cp )
{
    if ( central.flags != local.flags || central.raw != local.raw || u16 ( central.p + 10 ) != u16 ( local.p + 8 ) )
        bad ();
    const auto cu = central.path (), lu = local.path ();
    if ( !cu.isEmpty () && !lu.isEmpty () && cu != lu )
        bad ();
    auto name = cu.isEmpty () ? lu : cu;
    if ( ( central.flags & efs ) && !name.isEmpty () && name != central.raw )
        bad ();
    if ( name.isEmpty () )
        name = decode ( central.raw, ( central.flags & efs ) ? 65001 : cp );
    if ( name.isEmpty () || name.contains ( '\0' ) || name.size () > UINT16_MAX )
        throw Error{ "无法无损读取 ZIP 文件名，请检查所选编码。", QString::number ( cp ) };
    return name.replace ( '\\', '/' );
}

// The payload, any stream descriptor and unrecognized extras stay opaque.
// Local and directory order need not coincide. Emit each in its own order.
template <class Convert>
void rewrite (
    const QString&                source,
    const QString&                destination,
    int                           cp,
    const Engine&                 engine,
    Convert                       convertName,
    const std::function<void ()>& verify = {}
)
{
    check ( engine );
    QFile input ( source );
    if ( !input.open ( QIODevice::ReadOnly ) )
        throw Error{ "无法读取 ZIP 文件。", input.errorString () };
    const auto size = input.size ();
    if ( size < 22 )
        bad ();
    auto data = input.map ( 0, size );
    if ( !data )
        throw Error{ "无法映射 ZIP 文件。", input.errorString () };
    az_directory dir{};
    if ( az_directory_read ( data, size_t ( size ), &dir ) != AZ_OK || dir.count > 1'000'000 )
        bad ();
    std::vector<Member> members;
    members.reserve ( size_t ( dir.count ) );
    quint64 pos = dir.begin;
    for ( quint64 i = 0; i < dir.count; ++i )
    {
        check ( engine );
        Header central ( data, pos, dir.end, true );
        Header local ( data, central.local, dir.begin, false );
        auto   name        = logicalName ( central, local, cp );
        auto   replacement = convertName ( name, central, local );
        members.push_back ( { central.local, pos, central.packed, 0, std::move ( replacement ) } );
        pos += central.bytes;
    }
    if ( pos != dir.end )
        bad ();
    if ( verify )
        verify ();
    std::sort (
        members.begin (),
        members.end (),
        [] ( const Member& a, const Member& b )
        {
            return a.local < b.local;
        }
    );
    if ( members.empty () ? dir.begin != 0 : members.front ().local != 0 )
        bad ();
    QSaveFile out ( destination );
    if ( !out.open ( QIODevice::WriteOnly ) )
        throw Error{ "无法创建 ZIP 文件名转换副本。", out.errorString () };
    auto write = [ & ] ( const void* bytes, quint64 length )
    {
        auto p = static_cast<const char*> ( bytes );
        while ( length )
        {
            check ( engine );
            const auto n = qint64 ( std::min<quint64> ( length, 2 * 1024 * 1024 ) );
            if ( out.write ( p, n ) != n )
                throw Error{ "无法写入 ZIP 文件名转换副本。", out.errorString () };
            p += n;
            length -= n;
        }
    };
    auto block = [ & ] ( const QByteArray& buffer )
    {
        write ( buffer.constData (), buffer.size () );
    };
    for ( size_t i = 0; i < members.size (); ++i )
    {
        auto&      item = members[ i ];
        const auto end  = i + 1 < members.size () ? members[ i + 1 ].local : dir.begin;
        Header     local ( data, item.local, end, false );
        const auto begin = item.local + local.bytes;
        if ( item.packed > end - begin )
            bad ();
        item.rewritten = quint64 ( out.pos () );
        block ( local.make ( item.output ) );
        write ( data + begin, end - begin );
    }
    const auto start = quint64 ( out.pos () );
    std::sort (
        members.begin (),
        members.end (),
        [] ( const Member& a, const Member& b )
        {
            return a.central < b.central;
        }
    );
    for ( const auto& item : members )
    {
        Header central ( data, item.central, dir.end, true );
        block ( central.make ( item.output, item.rewritten ) );
    }
    const auto end       = quint64 ( out.pos () );
    const auto span      = end - start;
    const auto tailBytes = quint64 ( size ) - dir.end;
    if ( tailBytes > 65535 + 98 || ( dir.eocd != dir.end && dir.eocd != dir.end + 76 ) )
        bad ();
    QByteArray tail ( reinterpret_cast<const char*> ( data + dir.end ), qsizetype ( tailBytes ) );
    char*      e = tail.data ();
    if ( dir.eocd != dir.end )
    {
        put64 ( e + 40, span );
        put64 ( e + 48, start );
        put64 ( e + 64, end );
        e += 76;
    }
    else if ( start >= UINT32_MAX || span >= UINT32_MAX )
        bad ();
    if ( u32 ( data + dir.eocd + 12 ) != UINT32_MAX )
        put32 ( e + 12, quint32 ( std::min<quint64> ( span, UINT32_MAX ) ) );
    if ( u32 ( data + dir.eocd + 16 ) != UINT32_MAX )
        put32 ( e + 16, quint32 ( std::min<quint64> ( start, UINT32_MAX ) ) );
    block ( tail );
    input.unmap ( data );
    input.close ();
    check ( engine );
    if ( !out.commit () )
        throw Error{ "无法保存 ZIP 文件名转换副本。", out.errorString () };
}
} // namespace

struct ZipxNames::State
{
    QHash<QByteArray, SavedName> names;
    QSet<QByteArray>             withOpaque;
};

bool ZipxNames::supports ( int cp )
{
    return cp == 65001 || cp == 932 || cp == 936 || cp == 949 || cp == 950 || cp == 874 || cp == 737
        || ( cp >= 1250 && cp <= 1258 );
}

QString ZipxNames::decodeComment ( QByteArrayView bytes, int codepage )
{
    if ( codepage == 65001 || ( !codepage && bytes.isValidUtf8 () ) )
        return QString::fromUtf8 ( bytes );
#ifdef Q_OS_WIN
    // An explicit page applies even if these bytes also form valid UTF-8.
    // A malformed comment must not prevent opening the archive.
    QString    text ( bytes.size (), Qt::Uninitialized );
    const auto count = MultiByteToWideChar (
        codepage ? codepage : CP_ACP,
        0,
        bytes.data (),
        int ( bytes.size () ),
        reinterpret_cast<wchar_t*> ( text.data () ),
        int ( text.size () )
    );
    if ( count > 0 )
        return text.first ( count );
#else
    if ( codepage )
    {
        const auto utf8 = decode ( bytes, codepage );
        if ( !utf8.isEmpty () )
            return QString::fromUtf8 ( utf8 );
    }
#endif
    return QString::fromLocal8Bit ( bytes );
}

void ZipxNames::normalize ( const QString& source, const QString& utf8Copy, const Engine& engine )
{
    if ( QFileInfo::exists ( utf8Copy ) || QFileInfo ( utf8Copy ).isSymbolicLink () )
        throw Error{ "文件名转换需要新的临时副本。", utf8Copy };
    if ( !supports ( codepage ) )
        throw Error{ "不支持此 ZIP 文件名编码。", QString::number ( codepage ) };
    auto state = std::make_shared<State> ();
    rewrite (
        source,
        utf8Copy,
        codepage,
        engine,
        [ & ] ( const QByteArray& name, const Header& central, const Header& local )
        {
            if ( state->names.contains ( name ) )
                throw Error{ "压缩包中有重名路径。", QString::fromUtf8 ( name ) };
            SavedName  saved{ central.raw.toByteArray (), bool ( central.flags & efs ), {} };
            const bool opaque = !local.opaque.isEmpty () || !central.opaque.isEmpty ();
            if ( opaque )
                state->withOpaque.insert ( name );
            if ( opaque || !local.unicode.isEmpty () || !central.unicode.isEmpty () || !central.comment.isEmpty () )
                saved.metadata = std::make_shared<Metadata> (
                    local.unicode,
                    central.unicode,
                    central.comment.toByteArray (),
                    local.opaque,
                    central.opaque,
                    local.pathSlot,
                    central.pathSlot
                );
            state->names.insert ( name, std::move ( saved ) );
            return SavedName{ name, true, {} };
        }
    );
    original = std::move ( state );
}

void ZipxNames::restore ( const QString& utf8Copy, const Engine& engine, const QString& from, const QString& to ) const
{
    if ( !original || QFileInfo ( utf8Copy ).isSymbolicLink () )
        bad ();
    const auto oldPath = from.toUtf8 (), newPath = to.toUtf8 ();
    const auto newFolder   = newPath + '/';
    auto       pending     = original->withOpaque;
    bool       hasNewNames = false;
    rewrite (
        utf8Copy,
        utf8Copy,
        65001,
        engine,
        [ & ] ( const QByteArray& name, const Header& central, const Header& local )
        {
            // Map both the renamed item and its descendants back to their old
            // keys. The AES descriptor, like any other opaque field, must match.
            const bool renamed =
                !oldPath.isEmpty () && !newPath.isEmpty () && ( name == newPath || name.startsWith ( newFolder ) );
            const auto key = renamed ? oldPath + name.mid ( newPath.size () ) : name;
            const auto it  = original->names.constFind ( key );
            if ( it != original->names.cend () )
            {
                if ( pending.remove ( key )
                     && ( it->metadata->localOpaque != local.opaque || it->metadata->centralOpaque != central.opaque ) )
                    bad ();
                if ( !renamed )
                    return it.value ();
            }
            hasNewNames = true;
            SavedName saved{ name, true, {} };
            if ( codepage != 65001 )
            {
                auto bytes = encode ( name, codepage );
                if ( !bytes.isEmpty () )
                    saved = { std::move ( bytes ), false, {} };
            }
            if ( renamed && it != original->names.cend () && it->metadata )
            {
                auto metadata = std::make_shared<Metadata> ( *it->metadata );
                // A Unicode Path record is bound to the *encoded* bytes by
                // CRC. Rebuild it at its previous position for the new name.
                for ( auto* field : { &metadata->localPath, &metadata->centralPath } )
                    if ( !field->isEmpty () )
                    {
                        if ( name.size () > UINT16_MAX - 9 )
                            bad ();
                        field->resize ( 9 );
                        put16 ( field->data () + 2, quint16 ( name.size () + 5 ) );
                        ( *field )[ 4 ] = 1;
                        put32 (
                            field->data () + 5,
                            libdeflate_crc32 ( 0, saved.bytes.constData (), saved.bytes.size () )
                        );
                        field->append ( name );
                    }
                saved.metadata = std::move ( metadata );
            }
            return saved;
        },
        [ & ]
        {
            // A rename can silently discard extension fields in the external
            // writer. A pure deletion with no new names is unambiguous.
            if ( hasNewNames && !pending.isEmpty () )
                bad ();
        }
    );
}
} // namespace az::detail
