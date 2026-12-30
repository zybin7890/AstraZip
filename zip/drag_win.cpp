#include "drag_win.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <QSet>
// clang-format off
#include <qt_windows.h>
#include <shlobj.h>
#include <libdeflate.h>
#include <zlib.h>
// clang-format on

namespace az::detail
{
namespace
{
template <typename Interface, const IID& iid>
class ComObject : public Interface
{
    std::atomic<ULONG> refs{ 1 };

protected:
    virtual ~ComObject () = default;

public:
    HRESULT WINAPI QueryInterface ( REFIID id, void** out ) override
    {
        if ( !out )
            return E_POINTER;
        *out = nullptr;
        if ( id != IID_IUnknown && id != iid && !( iid == IID_IStream && id == IID_ISequentialStream ) )
            return E_NOINTERFACE;
        *out = static_cast<Interface*> ( this );
        AddRef ();
        return S_OK;
    }
    ULONG WINAPI AddRef () override
    {
        return ++refs;
    }
    ULONG WINAPI Release () override
    {
        const auto next = --refs;
        if ( !next )
            delete this;
        return next;
    }
};

// Keep the same immutable mapping for all members and clones, including
// receivers that retain a stream after DoDragDrop has returned.
struct Source
{
    HANDLE       file       = INVALID_HANDLE_VALUE;
    const uchar* data       = nullptr;
    quint64      mappedSize = 0;
    ~Source ()
    {
        if ( data )
            UnmapViewOfFile ( data );
        if ( file != INVALID_HANDLE_VALUE )
            CloseHandle ( file );
    }
    bool open ( const Archive& archive )
    {
        const auto path = QDir::toNativeSeparators ( archive.path );
        file            = CreateFileW (
            qUtf16Printable ( path ),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT,
            nullptr
        );
        if ( file == INVALID_HANDLE_VALUE )
            return false;
        BY_HANDLE_FILE_INFORMATION info{};
        constexpr DWORD            blockedAttrs =
            FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_OFFLINE;
        if ( !GetFileInformationByHandle ( file, &info ) || ( info.dwFileAttributes & blockedAttrs )
             || ( quint64 ( info.nFileSizeHigh ) << 32 | info.nFileSizeLow ) != quint64 ( archive.size ) )
            return false;
        // Explorer cannot attach the archive's ADS when receiving a virtual
        // file. Let the regular verified extraction preserve its origin.
        const auto zone = CreateFileW (
            qUtf16Printable ( path + ":Zone.Identifier" ),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr
        );
        if ( zone != INVALID_HANDLE_VALUE )
        {
            CloseHandle ( zone );
            return false;
        }
        if ( GetLastError () != ERROR_FILE_NOT_FOUND )
            return false;
        unchanged ( archive );
        auto mapping = CreateFileMappingW ( file, nullptr, PAGE_READONLY, 0, 0, nullptr );
        if ( !mapping )
            return false;
        data = static_cast<const uchar*> ( MapViewOfFile ( mapping, FILE_MAP_READ, 0, 0, 0 ) );
        CloseHandle ( mapping );
        if ( !data )
            return false;
        LARGE_INTEGER actualSize{};
        if ( !GetFileSizeEx ( file, &actualSize ) || actualSize.QuadPart < 0
             || quint64 ( actualSize.QuadPart ) != quint64 ( archive.size ) )
        {
            UnmapViewOfFile ( data );
            data = nullptr;
            return false;
        }
        mappedSize = quint64 ( actualSize.QuadPart );
        return true;
    }
};

bool hasValidWriteTime ( const Entry& entry )
{
    // Guard against bogus pre-1601 timestamps wrapping unsigned FILETIME ticks.
    return entry.modifiedMs > 0 && entry.modifiedMs < 100000000000000LL;
}

FILETIME writeTime ( const Entry& entry )
{
    const quint64 ticks = ( quint64 ( entry.modifiedMs ) + 11644473600000ULL ) * 10000ULL;
    return { DWORD ( ticks ), DWORD ( ticks >> 32 ) };
}

// A receiver may probe the length, rewind, or clone the stream. Seek is
// lazy, so a length probe never inflates a multi-gigabyte member.
class MemberStream final : public ComObject<IStream, IID_IStream>
{
    std::shared_ptr<Source> source;
    Entry                   item;
    qint64                  position = 0, decoded = 0, supplied = 0;
    quint32                 crc = 0;
    z_stream                z{};
    bool                    failed = false, ended = false;

    bool decode ( uchar* out, ULONG bytes )
    {
        if ( !source || !source->data || item.dataOffset > source->mappedSize
             || quint64 ( item.packed ) > source->mappedSize - item.dataOffset || decoded < 0
             || quint64 ( bytes ) > quint64 ( item.size - decoded ) )
            return false;
        const auto* start = source->data + item.dataOffset;
        if ( !item.deflated )
        {
            if ( quint64 ( decoded ) + bytes > quint64 ( item.packed ) )
                return false;
            if ( bytes )
                std::memcpy ( out, start + decoded, bytes );
        }
        else
        {
            if ( !z.state && inflateInit2 ( &z, -MAX_WBITS ) != Z_OK )
                return false;
            z.next_out      = out;
            z.avail_out     = bytes;
            const bool last = decoded + bytes == item.size;
            while ( !ended && ( z.avail_out || last ) )
            {
                if ( !z.avail_in && supplied < item.packed )
                {
                    z.avail_in = uInt ( std::min<qint64> ( item.packed - supplied, 1024 * 1024 ) );
                    z.next_in  = const_cast<uchar*> ( start + supplied );
                    supplied += z.avail_in;
                }
                // Even when the last call filled its buffer exactly, insist
                // on a real end-of-stream marker without extra output.
                uchar      tail   = 0;
                const bool finish = z.avail_out == 0;
                if ( finish )
                {
                    z.next_out  = &tail;
                    z.avail_out = 1;
                }
                const int code = inflate ( &z, Z_NO_FLUSH );
                if ( finish )
                {
                    if ( !z.avail_out )
                        return false;
                    z.avail_out = 0;
                }
                if ( code == Z_STREAM_END )
                    ended = true;
                else if ( code != Z_OK )
                    return false;
            }
            if ( z.avail_out || last != ended || ( ended && ( supplied != item.packed || z.avail_in ) ) )
                return false;
        }
        crc = libdeflate_crc32 ( crc, out, bytes );
        decoded += bytes;
        return decoded != item.size || crc == item.dataCrc;
    }
    bool advance ()
    {
        if ( position < decoded )
        {
            if ( z.state && inflateReset ( &z ) != Z_OK )
                return false;
            z.avail_in = 0;
            decoded = supplied = 0;
            crc                = 0;
            ended              = false;
        }
        std::array<uchar, 32 * 1024> discard;
        while ( decoded < position )
            if ( !decode ( discard.data (), ULONG ( std::min<qint64> ( position - decoded, discard.size () ) ) ) )
                return false;
        return true;
    }

public:
    MemberStream ( const std::shared_ptr<Source>& src, const Entry& entry, qint64 offset = 0 )
        : source ( src )
        , item ( entry )
        , position ( offset )
    {
    }
    ~MemberStream () override
    {
        if ( z.state )
            inflateEnd ( &z );
    }
    HRESULT WINAPI Read ( void* out, ULONG count, ULONG* got ) override
    {
        if ( got )
            *got = 0;
        if ( !count )
            return S_OK;
        if ( !out )
            return STG_E_INVALIDPOINTER;
        if ( failed )
            return STG_E_READFAULT;
        const auto n = ULONG ( std::min<qint64> ( count, item.size - position ) );
        if ( !n && ( ended || ( !item.deflated && decoded == item.size ) ) )
            return S_FALSE;
        if ( ( position != decoded && !advance () ) || !decode ( static_cast<uchar*> ( out ), n ) )
        {
            failed = true;
            return STG_E_READFAULT;
        }
        if ( got )
            *got = n;
        position += n;
        return n == count ? S_OK : S_FALSE;
    }
    HRESULT WINAPI Seek ( LARGE_INTEGER offset, DWORD origin, ULARGE_INTEGER* result ) override
    {
        const auto base = origin == STREAM_SEEK_SET ? 0 : origin == STREAM_SEEK_CUR ? position : item.size;
        if ( origin > STREAM_SEEK_END || offset.QuadPart < -base || offset.QuadPart > item.size - base )
            return STG_E_INVALIDFUNCTION;
        position = base + offset.QuadPart;
        if ( result )
            result->QuadPart = position;
        return S_OK;
    }
    HRESULT WINAPI Stat ( STATSTG* value, DWORD flags ) override
    {
        if ( !value )
            return STG_E_INVALIDPOINTER;
        *value                 = {};
        value->type            = STGTY_STREAM;
        value->cbSize.QuadPart = item.size;
        value->grfMode         = STGM_READ;
        if ( hasValidWriteTime ( item ) )
            value->mtime = writeTime ( item );
        if ( !( flags & STATFLAG_NONAME ) )
        {
            const auto name = item.name ();
            const auto size = ( name.size () + 1 ) * sizeof ( wchar_t );
            value->pwcsName = static_cast<wchar_t*> ( CoTaskMemAlloc ( size ) );
            if ( !value->pwcsName )
                return E_OUTOFMEMORY;
            std::memcpy ( value->pwcsName, name.utf16 (), size );
        }
        return S_OK;
    }
    HRESULT WINAPI Clone ( IStream** out ) override
    {
        if ( !out )
            return E_POINTER;
        *out = new ( std::nothrow ) MemberStream ( source, item, position );
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT WINAPI
    CopyTo ( IStream* dest, ULARGE_INTEGER bytes, ULARGE_INTEGER* read, ULARGE_INTEGER* written ) override
    {
        if ( !dest )
            return STG_E_INVALIDPOINTER;
        if ( read )
            *read = {};
        if ( written )
            *written = {};
        std::array<uchar, 64 * 1024> buffer;
        for ( auto left = bytes.QuadPart; left; )
        {
            ULONG      n = 0, done = 0;
            const auto status = Read ( buffer.data (), ULONG ( std::min<quint64> ( left, buffer.size () ) ), &n );
            if ( FAILED ( status ) )
                return status;
            if ( !n )
                return S_OK;
            if ( read )
                read->QuadPart += n;
            const auto result = dest->Write ( buffer.data (), n, &done );
            if ( written )
                written->QuadPart += done;
            if ( FAILED ( result ) || n != done )
                return FAILED ( result ) ? result : STG_E_WRITEFAULT;
            left -= n;
            if ( status == S_FALSE )
                return S_OK;
        }
        return S_OK;
    }
    HRESULT WINAPI Write ( const void*, ULONG, ULONG* ) override
    {
        return STG_E_ACCESSDENIED;
    }
    HRESULT WINAPI SetSize ( ULARGE_INTEGER ) override
    {
        return STG_E_ACCESSDENIED;
    }
    HRESULT WINAPI Commit ( DWORD ) override
    {
        return S_OK;
    }
    HRESULT WINAPI Revert () override
    {
        return E_NOTIMPL;
    }
    HRESULT WINAPI LockRegion ( ULARGE_INTEGER, ULARGE_INTEGER, DWORD ) override
    {
        return STG_E_INVALIDFUNCTION;
    }
    HRESULT WINAPI UnlockRegion ( ULARGE_INTEGER, ULARGE_INTEGER, DWORD ) override
    {
        return STG_E_INVALIDFUNCTION;
    }
};

class Files final : public ComObject<IDataObject, IID_IDataObject>
{
    std::shared_ptr<Source> source;
    QList<Entry>            entries;
    const CLIPFORMAT        descriptor = CLIPFORMAT ( RegisterClipboardFormatW ( L"FileGroupDescriptorW" ) );
    const CLIPFORMAT        contents   = CLIPFORMAT ( RegisterClipboardFormatW ( L"FileContents" ) );

public:
    Files ( std::shared_ptr<Source> data, QList<Entry> members )
        : source ( std::move ( data ) )
        , entries ( std::move ( members ) )
    {
    }
    HRESULT WINAPI QueryGetData ( FORMATETC* format ) override
    {
        if ( !format )
            return E_POINTER;
        if ( format->dwAspect != DVASPECT_CONTENT )
            return DV_E_DVASPECT;
        if ( format->cfFormat == descriptor )
            return ( format->tymed & TYMED_HGLOBAL ) ? S_OK : DV_E_TYMED;
        if ( format->cfFormat == contents )
        {
            if ( format->lindex < -1 || format->lindex >= entries.size () )
                return DV_E_LINDEX;
            return ( format->tymed & TYMED_ISTREAM ) ? S_OK : DV_E_TYMED;
        }
        return DV_E_FORMATETC;
    }
    HRESULT WINAPI GetData ( FORMATETC* format, STGMEDIUM* output ) override
    {
        if ( !output )
            return E_POINTER;
        *output           = {};
        const auto status = QueryGetData ( format );
        if ( status != S_OK )
            return status;
        if ( format->cfFormat == contents )
        {
            auto* stream = new ( std::nothrow ) MemberStream ( source, entries.at ( std::max ( 0L, format->lindex ) ) );
            if ( !stream )
                return E_OUTOFMEMORY;
            output->tymed = TYMED_ISTREAM;
            output->pstm  = stream;
            return S_OK;
        }
        const auto size   = offsetof ( FILEGROUPDESCRIPTORW, fgd ) + entries.size () * sizeof ( FILEDESCRIPTORW );
        const auto handle = GlobalAlloc ( GHND, size );
        if ( !handle )
            return E_OUTOFMEMORY;
        auto* group = static_cast<FILEGROUPDESCRIPTORW*> ( GlobalLock ( handle ) );
        if ( !group )
        {
            GlobalFree ( handle );
            return E_OUTOFMEMORY;
        }
        group->cItems = UINT ( entries.size () );
        for ( UINT i = 0; i < group->cItems; ++i )
        {
            const auto& entry     = entries.at ( i );
            auto&       info      = group->fgd[ i ];
            info.dwFlags          = FD_UNICODE | FD_FILESIZE | FD_ATTRIBUTES | FD_PROGRESSUI;
            info.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
            info.nFileSizeHigh    = DWORD ( quint64 ( entry.size ) >> 32 );
            info.nFileSizeLow     = DWORD ( entry.size );
            if ( hasValidWriteTime ( entry ) )
            {
                info.dwFlags |= FD_WRITESTIME;
                info.ftLastWriteTime = writeTime ( entry );
            }
            const auto name = entry.name ();
            name.toWCharArray ( info.cFileName );
            info.cFileName[ name.size () ] = L'\0';
        }
        GlobalUnlock ( handle );
        output->tymed   = TYMED_HGLOBAL;
        output->hGlobal = handle;
        return S_OK;
    }
    HRESULT WINAPI EnumFormatEtc ( DWORD direction, IEnumFORMATETC** out ) override
    {
        if ( direction != DATADIR_GET )
            return E_NOTIMPL;
        FORMATETC formats[] = {
            { descriptor, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL },
            { contents, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM }
        };
        return SHCreateStdEnumFmtEtc ( 2, formats, out );
    }
    HRESULT WINAPI GetCanonicalFormatEtc ( FORMATETC*, FORMATETC* out ) override
    {
        if ( out )
            out->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT WINAPI GetDataHere ( FORMATETC*, STGMEDIUM* ) override
    {
        return E_NOTIMPL;
    }
    HRESULT WINAPI SetData ( FORMATETC*, STGMEDIUM*, BOOL ) override
    {
        return E_NOTIMPL;
    }
    HRESULT WINAPI DAdvise ( FORMATETC*, DWORD, IAdviseSink*, DWORD* ) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT WINAPI DUnadvise ( DWORD ) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT WINAPI EnumDAdvise ( IEnumSTATDATA** ) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }
};

class DragSource final : public ComObject<IDropSource, IID_IDropSource>
{
public:
    HRESULT WINAPI QueryContinueDrag ( BOOL escape, DWORD keys ) override
    {
        if ( escape || keys & MK_RBUTTON )
            return DRAGDROP_S_CANCEL;
        return keys & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT WINAPI GiveFeedback ( DWORD ) override
    {
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }
};
} // namespace

IDataObject* zipDragData ( const Archive& archive, const QStringList& selection )
{
    // Keep real paths for applications expecting CF_HDROP on small drags.
    constexpr qint64 threshold = 16 * 1024 * 1024;
    if ( !archive.nativeZip || archive.encrypted || archive.volumes != 1 || archive.zipxView || archive.zipxParts
         || archive.adaptive || !archive.inner.isEmpty () || archive.size < 22 || quint64 ( archive.size ) > PTRDIFF_MAX
         || selection.isEmpty () )
        return nullptr;
    try
    {
        QList<Entry>  entries;
        QSet<QString> names;
        qint64        remaining = threshold;
        for ( const auto& path : selection )
        {
            const auto& item = archive.entry ( path );
            const auto  name = item.name ();
            const auto  key  = name.toCaseFolded ();
            if ( item.folder || item.encrypted || item.link || item.synthetic || item.size < 0 || item.packed < 0
                 || ( !item.deflated && item.packed != item.size ) || item.dataOffset > quint64 ( archive.size )
                 || quint64 ( item.packed ) > quint64 ( archive.size ) - item.dataOffset || !validPath ( name )
                 || name.size () >= MAX_PATH || names.contains ( key ) )
                return nullptr;
            names.insert ( key );
            entries.append ( item );
            remaining -= std::min ( remaining, item.size );
        }
        if ( remaining )
            return nullptr;
        auto source = std::make_shared<Source> ();
        if ( !source->open ( archive ) )
            return nullptr;
        return new ( std::nothrow ) Files ( std::move ( source ), std::move ( entries ) );
    }
    catch ( const Error& )
    {
        return nullptr;
    }
}

bool dragZipFiles ( const Archive& archive, const QStringList& selection )
{
    // Preserve Shift compatibility: holding Shift requests the regular
    // extracted-file drag route instead of virtual streams.
    if ( GetKeyState ( VK_SHIFT ) & 0x8000 )
        return false;
    auto* data = zipDragData ( archive, selection );
    if ( !data )
        return false;
    auto* source = new ( std::nothrow ) DragSource;
    if ( !source )
    {
        data->Release ();
        return false;
    }
    DWORD effect = DROPEFFECT_NONE;
    // Qt's Windows platform plugin initializes OLE on the GUI thread.
    const auto status = DoDragDrop ( data, source, DROPEFFECT_COPY, &effect );
    source->Release ();
    data->Release ();
    // Never launch a second drag after the user pressed Escape or dropped
    // onto an incompatible target.
    return SUCCEEDED ( status );
}
} // namespace az::detail
