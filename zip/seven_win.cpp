// AstraZip | 7-Zip handlers and the bounded LZMA2 block decoder.
#include "archive.h"
#include "seven_blocks.h"

#include <libdeflate.h>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QSemaphore>
#include <QSet>
#include <QThread>
#include <QThreadPool>
#ifdef Q_OS_WIN
#include <QStorageInfo>
#include <cstring>
#include <memory>
#include <thread>
// clang-format off
#include <windows.h>
#include <propidl.h>
#include <oleauto.h>
#include <combaseapi.h>
// clang-format on
#else
#include "seven_linux.h"
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <vector>

namespace az::detail
{
// Keep external linkage for COM types implemented by the DLL (including under LTO).
namespace seven
{
#ifdef Q_OS_WIN
// Cache the bundled 7z.dll handle for the lifetime of the process to avoid
// repeated LoadLibraryExW/FreeLibrary overhead on every open/test/extract call.
HMODULE cachedDll ()
{
    static std::mutex lock;
    static HMODULE    handle = nullptr;
    static QString    loadedPath;
    const QString     program = Engine::executable ();
    if ( program.isEmpty () )
        return nullptr;
    const auto      library = QDir::toNativeSeparators ( QFileInfo ( program ).absolutePath () + "/7z.dll" );
    std::lock_guard guard ( lock );
    if ( handle && loadedPath == library )
        return handle;
    HMODULE next = LoadLibraryExW (
        qUtf16Printable ( library ),
        nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32
    );
    if ( next )
    {
        handle     = next;
        loadedPath = library;
    }
    return next;
}
#endif
// Binary interface subset of 7-Zip's IStream.h, IArchive.h and PropID.h.
struct Format
{
    BYTE        id;
    const char* name;
    bool        stream = false;
};
Format detect ( const Archive& a )
{
    if ( !a.tarData.isNull () || !a.inner.isEmpty () )
        return { 0xee, "tar" };
    const auto ext = QFileInfo ( a.path ).suffix ().toLower ();
    if ( ext == "7z" )
        return { 7, "7z" };
    if ( ext == "tar" )
        return { 0xee, "tar" };
    if ( ext == "zipx" )
        return { 1, "zip" };
    if ( ext == "cab" )
        return { 8, "cab" };
    if ( ext == "ar" || ext == "deb" )
        return { 0xec, "ar" };
    if ( ext == "lzma" )
        return { 0x0a, "lzma", true };
    if ( ext == "cpio" )
        return { 0xed, "cpio" };
    if ( ext == "rar" || ext == "cbr" )
    {
        QFile in ( a.path );
        if ( in.open ( QIODevice::ReadOnly ) && in.read ( 8 ) == QByteArray ( "Rar!\x1a\x07\x01\0", 8 ) )
            return { 0xcc, "rar5" };
        return { 3, "rar" };
    }
    if ( ext == "gz" || ext == "tgz" || ext == "gzip" )
        return { 0xef, "gzip", true };
    if ( ext == "xz" || ext == "txz" )
        return { 0x0c, "xz", true };
    if ( ext == "bz2" || ext == "tbz" || ext == "tbz2" )
        return { 2, "bzip2", true };
    if ( ext == "zst" || ext == "tzst" )
        return { 0x0e, "zstd", true };
    return {};
}
constexpr GUID sevenId ( BYTE group, BYTE id )
{
    return { 0x23170F69, 0x40C1, 0x278A, { 0, 0, 0, group, 0, id, 0, 0 } };
}
constexpr GUID archiveId = sevenId ( 6, 0x60 );
struct Input : IUnknown
{
    virtual HRESULT WINAPI Read ( void*, UINT, UINT* )   = 0;
    virtual HRESULT WINAPI Seek ( INT64, UINT, UINT64* ) = 0;
};
struct Output : IUnknown
{
    virtual HRESULT WINAPI Write ( const void*, UINT, UINT* ) = 0;
};
struct Callback : IUnknown
{
    virtual HRESULT WINAPI SetTotal ( UINT64 )               = 0;
    virtual HRESULT WINAPI SetCompleted ( const UINT64* )    = 0;
    virtual HRESULT WINAPI GetStream ( UINT, Output**, INT ) = 0;
    virtual HRESULT WINAPI PrepareOperation ( INT )          = 0;
    virtual HRESULT WINAPI SetOperationResult ( INT )        = 0;
};
struct Reader : IUnknown
{
    virtual HRESULT WINAPI Open ( Input*, const UINT64*, IUnknown* )     = 0;
    virtual HRESULT WINAPI Close ()                                      = 0;
    virtual HRESULT WINAPI GetNumberOfItems ( UINT* )                    = 0;
    virtual HRESULT WINAPI GetProperty ( UINT, PROPID, PROPVARIANT* )    = 0;
    virtual HRESULT WINAPI Extract ( const UINT*, UINT, INT, Callback* ) = 0;
    virtual HRESULT WINAPI GetArchiveProperty ( PROPID, PROPVARIANT* )   = 0;
};

enum Property : PROPID
{
    Path            = 3,
    IsDir           = 6,
    Size            = 7,
    Packed          = 8,
    Attributes      = 9,
    Modified        = 12,
    Solid           = 13,
    Encrypted       = 15,
    Crc             = 19,
    Anti            = 21,
    Method          = 22,
    Comment         = 28,
    PhysicalSize    = 44,
    Characteristics = 47,
    Posix           = 53,
    SymLink         = 54,
    AltStream       = 63,
    IsVolume        = 35,
    Links           = 37,
    Volumes         = 39,
    ErrorFlags      = 71,
    WarningFlags    = 72,
    Reparse         = 89,
    HardLink        = 90,
    CopyLink        = 95,
    SplitBefore     = 16,
    SplitAfter      = 17
};

// The caller retains the initial reference until the synchronous handler closes.
template <class Interface, BYTE group, BYTE id>
struct Local : Interface
{
    std::atomic<ULONG> refs{ 1 };
    ULONG WINAPI       AddRef () override
    {
        return ++refs;
    }
    ULONG WINAPI Release () override
    {
        return --refs;
    }
    HRESULT WINAPI QueryInterface ( REFIID iid, void** out ) override
    {
        *out = nullptr;
        if ( iid != IID_IUnknown && iid != sevenId ( group, id ) )
            return E_NOINTERFACE;
        *out = static_cast<Interface*> ( this );
        AddRef ();
        return S_OK;
    }
};

struct Source final : Local<Input, 3, 3>
{
#ifdef Q_OS_WIN
    HANDLE guard = INVALID_HANDLE_VALUE;
    ~Source ()
    {
        if ( guard != INVALID_HANDLE_VALUE )
            CloseHandle ( guard );
    }
#endif
    QFile      input;
    QBuffer    memory;
    QIODevice* stream = nullptr;
    bool       open ( const Archive& a )
    {
        if ( !a.tarData.isNull () )
        {
            memory.setData ( a.tarData );
            stream = &memory;
            return memory.open ( QIODevice::ReadOnly );
        }
        input.setFileName ( a.source () );
        stream = &input;
#ifdef Q_OS_WIN
        // Keep the same deny-write sharing as the original Win32 source.
        guard = CreateFileW (
            qUtf16Printable ( QDir::toNativeSeparators ( a.source () ) ),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr
        );
        if ( guard == INVALID_HANDLE_VALUE )
            return false;
#endif
        if ( !input.open ( QIODevice::ReadOnly | QIODevice::Unbuffered ) )
            return false;
        return !a.inner.isEmpty () || input.size () == a.size;
    }
    HRESULT WINAPI Read ( void* p, UINT n, UINT* done ) override
    {
        const qint64 count = stream->read ( static_cast<char*> ( p ), n );
        if ( done )
            *done = count < 0 ? 0 : UINT ( count );
        return count < 0 ? E_FAIL : S_OK;
    }
    HRESULT WINAPI Seek ( INT64 offset, UINT origin, UINT64* pos ) override
    {
        const qint64 base = origin == 0 ? 0 : origin == 1 ? stream->pos () : origin == 2 ? stream->size () : -1;
        if ( base < 0 || offset < -base || offset > INT64_MAX - base || !stream->seek ( base + offset ) )
            return E_FAIL;
        if ( pos )
            *pos = UINT64 ( base + offset );
        return S_OK;
    }
};

struct Value : PROPVARIANT
{
    Value ()
        : PROPVARIANT{}
    {
    }
    ~Value ()
    {
        PropVariantClear ( this );
    }
    QString text () const
    {
        return vt == VT_BSTR ? QString::fromWCharArray ( bstrVal, SysStringLen ( bstrVal ) ) : QString ();
    }
    bool set () const
    {
        return vt != VT_EMPTY && !( vt == VT_BOOL && !boolVal ) && !( vt == VT_UI4 && !ulVal )
            && !( vt == VT_BSTR && !SysStringLen ( bstrVal ) );
    }
};

struct Session
{
    Source  source;
    Format  format{};
    Reader* reader = nullptr;
    ~Session ()
    {
        if ( reader )
        {
            reader->Close ();
            reader->Release ();
        }
    }
    bool open ( const Archive& a )
    {
        format = detect ( a );
        if ( !format.id )
            return false;
        const GUID sevenClass{ 0x23170F69, 0x40C1, 0x278A, { 0x10, 0, 0, 1, 0x10, format.id, 0, 0 } };
        using Factory = HRESULT ( WINAPI* ) ( const GUID*, const GUID*, void** );
#ifdef Q_OS_WIN
        HMODULE dll = cachedDll ();
        if ( !dll )
            return false;
        auto create = reinterpret_cast<Factory> ( GetProcAddress ( dll, "CreateObject" ) );
#else
        if ( !module ().compatible )
            return false;
        auto create = reinterpret_cast<Factory> ( module ().library.resolve ( "CreateObject" ) );
#endif
        void* object = nullptr;
        if ( !create || create ( &sevenClass, &archiveId, &object ) != S_OK || !object )
            return false;
        reader = static_cast<Reader*> ( object );
        if ( !source.open ( a ) )
            return false;
        constexpr UINT64 start = 0;
        if ( reader->Open ( &source, &start, nullptr ) != S_OK )
            return false;
        Value volume, count;
        return clean () && reader->GetArchiveProperty ( IsVolume, &volume ) == S_OK && !volume.set ()
            && reader->GetArchiveProperty ( Volumes, &count ) == S_OK
            && ( count.vt == VT_EMPTY || ( count.vt == VT_UI4 && count.ulVal <= 1 ) );
    }
    bool clean () const
    {
        Value physical, errors, warnings;
        return reader->GetArchiveProperty ( PhysicalSize, &physical ) == S_OK
            && ( ( format.stream && physical.vt == VT_EMPTY )
                 || ( physical.vt == VT_UI8 && physical.uhVal.QuadPart == UINT64 ( source.stream->size () ) ) )
            && reader->GetArchiveProperty ( ErrorFlags, &errors ) == S_OK && !errors.set ()
            && reader->GetArchiveProperty ( WarningFlags, &warnings ) == S_OK && !warnings.set ();
    }
    bool list ( Archive& a, const Engine& engine )
    {
        UINT  count = 0;
        Value solid, method;
        if ( reader->GetNumberOfItems ( &count ) != S_OK || count > 1000000
             || reader->GetArchiveProperty ( Solid, &solid ) != S_OK
             || reader->GetArchiveProperty ( Method, &method ) != S_OK )
            return false;
        a.solid  = solid.set ();
        a.format = QString::fromLatin1 ( format.name );
        a.method = method.text ();
#ifdef Q_OS_WIN
        if ( format.id == 0xee && GetACP () != CP_UTF8 )
        {
            // The TAR handler maps invalid UTF-8 bytes into private-use
            // characters. Let the command path reopen it with the local
            // code page so that listing and extracting agree on the name.
            Value characteristics;
            if ( reader->GetArchiveProperty ( Characteristics, &characteristics ) == S_OK
                 && characteristics.text ().contains ( "UTF8-ERROR" ) )
                return false;
        }
#endif
        a.entries.reserve ( count );
        for ( UINT i = 0; i < count; ++i )
        {
            if ( engine.cancelled && engine.cancelled () )
                throw Error{ "已取消", {}, Error::Cancelled };
            auto get = [ & ] ( Property key, Value& v )
            {
                return reader->GetProperty ( i, key, &v ) == S_OK;
            };
            Value path, dir, size, packed, attr, modified, crc, codec, comment, encrypted, mode;
            if ( !get ( Path, path ) || ( path.vt != VT_BSTR && !( format.stream && path.vt == VT_EMPTY ) )
                 || !get ( IsDir, dir ) || ( dir.vt != VT_BOOL && dir.vt != VT_EMPTY ) || !get ( Size, size )
                 || ( size.vt != VT_UI8 && size.vt != VT_UI4 && !( format.stream && size.vt == VT_EMPTY ) )
                 || !get ( Packed, packed ) || !get ( Attributes, attr ) || !get ( Modified, modified )
                 || !get ( Crc, crc ) || !get ( Method, codec ) || !get ( Comment, comment )
                 || !get ( Encrypted, encrypted ) || encrypted.set () || !get ( Posix, mode ) )
                return false;
            Entry e;
            e.path = path.text ().replace ( '\\', '/' );
            if ( format.stream && e.path.isEmpty () )
            {
                const auto fi = QFileInfo ( a.path );
                e.path        = fi.completeBaseName ();
                if ( QStringList{ "tgz", "txz", "tbz", "tbz2", "tzst" }.contains ( fi.suffix ().toLower () ) )
                    e.path += ".tar";
            }
            e.folder = dir.set ();
            if ( format.id != 7 )
            {
                if ( e.folder && e.path.endsWith ( '/' ) )
                    e.path.chop ( 1 );
                while ( e.path.startsWith ( "./" ) )
                    e.path.remove ( 0, 2 );
                if ( e.folder && ( e.path.isEmpty () || e.path == "." ) )
                    return false;
            }
            Value before, after;
            if ( !get ( SplitBefore, before ) || !get ( SplitAfter, after ) || before.set () || after.set () )
                return false;
            for ( auto key : { Anti, SymLink, HardLink, AltStream, Reparse, CopyLink } )
            {
                Value link;
                if ( !get ( key, link ) )
                    return false;
                if ( key == HardLink && format.id == 0xee && link.set () )
                    a.tarHardLinks = true;
                else
                    e.link |= link.set ();
            }
            const DWORD flags = attr.vt == VT_UI4 ? attr.ulVal : 0;
            Value       links;
            if ( !get ( Links, links ) )
                return false;
            if ( !e.folder
                 && ( ( links.vt == VT_UI4 && links.ulVal > 1 )
                      || ( links.vt == VT_UI8 && links.uhVal.QuadPart > 1 ) ) )
                e.link = true;
            const DWORD unixMode = mode.vt == VT_UI4 ? mode.ulVal : flags >> 16;
            const DWORD type     = unixMode & 0170000;
            e.link |=
                ( flags & FILE_ATTRIBUTE_REPARSE_POINT ) || ( type && type != ( e.folder ? 0040000u : 0100000u ) );
            if ( e.link || !validPath ( e.path ) )
                throw Error{ "压缩包包含不安全的路径或特殊条目。", e.path };
#ifdef Q_OS_LINUX
            // A fallback here can decode the entire compressed TAR a second time.
            // Regular owner-writable data files need only creation-time permissions.
            // Keep executables, special modes and nonstandard directories with 7z.
            const auto bits = unixMode & 07777u;
            if ( format.id == 0xee && !e.folder && ( bits & ~0044u ) == 0600u )
            {
                e.tarPermissions = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
                if ( bits & 0040u )
                    e.tarPermissions |= QFileDevice::ReadGroup;
                if ( bits & 0004u )
                    e.tarPermissions |= QFileDevice::ReadOther;
            }
            else if ( bits && bits != ( e.folder ? 0755u : 0644u ) )
                return false;
#endif
            // Delegate uncommon Windows metadata to the full 7z executable.
            if ( flags & ( FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_READONLY ) )
                return false;
            if ( ( size.vt == VT_UI8 && size.uhVal.QuadPart > INT64_MAX )
                 || ( packed.vt == VT_UI8 && packed.uhVal.QuadPart > INT64_MAX ) )
                throw Error{ "压缩包中的文件大小超出范围。", e.path };
            if ( size.vt == VT_UI8 )
                e.size = size.uhVal.QuadPart;
            if ( size.vt == VT_UI4 )
                e.size = size.ulVal;
            if ( format.id == 0xee && !e.folder && !e.size )
            {
                // A missing target can leave the HardLink property empty.
                Value kind;
                if ( !get ( Characteristics, kind ) )
                    return false;
                const auto type = kind.text ().section ( ' ', 0, 0 );
                if ( type == "1" )
                    a.tarHardLinks = true;
                if ( type == "2" )
                    throw Error{ "压缩包包含符号链接。", e.path };
            }
            if ( format.id == 1
                 && ( e.size > 256 * 1024 * 1024 || e.size > qint64 ( engine.memoryMiB ) * 1024 * 1024 ) )
                return false;
            if ( packed.vt == VT_UI4 )
                e.packed = packed.ulVal;
            if ( packed.vt == VT_UI8 )
                e.packed = packed.uhVal.QuadPart;
            if ( crc.vt == VT_UI4 )
                e.crc = QString ( "%1" ).arg ( crc.ulVal, 8, 16, QChar ( '0' ) ).toUpper ();
            else if ( e.size && ( format.id == 7 || format.id == 1 ) )
                return false;
            e.method  = codec.text ();
            e.comment = comment.text ();
            if ( modified.vt == VT_FILETIME )
            {
                const auto ticks =
                    ( quint64 ( modified.filetime.dwHighDateTime ) << 32 ) | modified.filetime.dwLowDateTime;
                e.modifiedMs = qint64 ( ticks / 10000 ) - 11644473600000LL;
                if ( !a.entries.isEmpty () && a.entries.constLast ().modifiedMs == e.modifiedMs
                     && !a.entries.constLast ().modified.isEmpty () )
                    e.modified = a.entries.constLast ().modified;
                else
                    e.modified = QDateTime::fromMSecsSinceEpoch ( e.modifiedMs ).toString ( "yyyy-MM-dd HH:mm:ss" );
            }
            if ( e.folder )
                e.attributes += 'D';
            if ( flags & FILE_ATTRIBUTE_ARCHIVE )
                e.attributes += 'A';
            a.entries.append ( std::move ( e ) );
        }
        return true;
    }
};

#ifdef Q_OS_WIN
// The 7-Zip handler owns its buffer only until Write returns. Copy bounded
// spans into a FIFO, with one consumer and one staged output. The caller
// opens the file first and waits for the last write before checking it.
class LargeWriter
{
    // Up to 16 MiB of payload in page-aligned buffers.
    static constexpr unsigned span  = 512 * 1024;
    static constexpr int      count = 32;
    struct alignas ( 4096 ) Slot
    {
        char     data[ span ];
        unsigned size;
    };
    std::unique_ptr<Slot[]> queue    = std::make_unique_for_overwrite<Slot[]> ( count );
    size_t                  produced = 0;
    QSemaphore              available{ count }, pending;
    std::atomic_bool        failed{ false };
    std::thread             worker;

public:
    explicit LargeWriter ( QFile& file )
        : worker (
              [ this, &file ]
              {
                  size_t consumed = 0;
                  for ( ;; )
                  {
                      pending.acquire ();
                      const auto& slot = queue[ consumed++ % count ];
                      if ( !slot.size )
                          return;
                      // Drain the queue even on failure so neither cancellation
                      // nor a disk error can leave the producer blocked.
                      try
                      {
                          if ( !failed && file.write ( slot.data, slot.size ) != slot.size )
                              failed = true;
                      }
                      catch ( ... )
                      {
                          failed = true;
                      }
                      available.release ();
                  }
              }
          )
    {
    }
    ~LargeWriter ()
    {
        finish ();
    }
    bool put ( const char* data, unsigned length )
    {
        while ( length )
        {
            available.acquire ();
            if ( failed )
            {
                available.release ();
                return false;
            }
            auto&      slot = queue[ produced++ % count ];
            const auto n    = std::min ( span, length );
            std::memcpy ( slot.data, data, n );
            slot.size = n;
            pending.release ();
            length -= n;
            data += n;
        }
        return true;
    }
    bool finish ()
    {
        if ( worker.joinable () )
        {
            available.acquire ();
            queue[ produced % count ].size = 0;
            pending.release ();
            worker.join ();
        }
        return !failed;
    }
};
#endif

struct Sink final : Local<Output, 3, 2>
{
    QFile         file;
    const Engine& engine;
    qint64        left       = 0;
    QByteArray*   cache      = nullptr;
    qint64        cacheLimit = 0;
    bool          overflow   = false;
#ifdef Q_OS_WIN
    std::unique_ptr<LargeWriter> writer;
#endif
    explicit Sink ( const Engine& e )
        : engine ( e )
    {
    }
    HRESULT WINAPI Write ( const void* data, UINT size, UINT* done ) override
    {
        if ( done )
            *done = 0;
        try
        {
            if ( engine.cancelled && engine.cancelled () )
                return E_ABORT;
            if ( left >= 0 && size > left )
                return E_FAIL;
            if ( cache )
            {
                if ( size > cacheLimit - cache->size () )
                {
                    overflow = true;
                    return E_FAIL;
                }
                cache->append ( static_cast<const char*> ( data ), size );
            }
#ifdef Q_OS_WIN
            else if ( writer )
            {
                if ( !writer->put ( static_cast<const char*> ( data ), size ) )
                    return E_FAIL;
            }
#endif
            else if ( file.write ( static_cast<const char*> ( data ), size ) != size )
                return E_FAIL;
            if ( left >= 0 )
                left -= size;
            if ( done )
                *done = size;
            return S_OK;
        }
        catch ( ... )
        {
            return E_FAIL;
        }
    }
};

struct Extractor final : Local<Callback, 6, 0x20>
{
    const Archive& archive;
    const QString& stage;
    Sink           sink;
    QSet<QString>  created;
    void           directory ( const QString& path )
    {
        if ( created.contains ( path ) )
            return;
#ifdef Q_OS_WIN
        if ( !stage.isEmpty () && path.startsWith ( stage + '/' ) )
        {
            const auto slash = path.lastIndexOf ( '/' );
            if ( slash > stage.size () )
                directory ( path.left ( slash ) );
            auto native = QDir::toNativeSeparators ( path );
            if ( !native.startsWith ( "\\\\?\\" ) )
                native = native.startsWith ( "\\\\" ) ? "\\\\?\\UNC\\" + native.mid ( 2 ) : "\\\\?\\" + native;
            if ( !CreateDirectoryW ( reinterpret_cast<LPCWSTR> ( native.utf16 () ), nullptr )
                 && GetLastError () != ERROR_ALREADY_EXISTS )
                ensureDirectory ( path );
            created.insert ( path );
            return;
        }
#endif
        // The extraction stage is private. Only this callback creates its directories.
        ensureDirectory ( path );
        created.insert ( path );
    }
    void precreateDirectories ()
    {
        if ( stage.isEmpty () || archive.files < 16 )
            return;
        QSet<QString> dirs;
        for ( const auto& item : archive.entries )
        {
            if ( item.synthetic )
                continue;
            const auto rel = item.folder ? item.path : item.parent ();
            if ( !rel.isEmpty () )
                dirs.insert ( rel );
        }
        QList<QString> sorted = dirs.values ();
        std::sort ( sorted.begin (), sorted.end () );
        for ( const auto& rel : sorted )
            directory ( stage + '/' + rel );
    }
    UINT next    = 0;
    int  percent = -1;
    // Only queue verified items. Reuse bounded buffers so the decoder
    // can fill one while the other files are being written.
    struct Buffer
    {
        QSemaphore          available{ 1 };
        QByteArray          data;
        QList<const Entry*> items;
    };
    std::array<Buffer, 16> buffers;
    bool                   mapOutput = false;
#ifdef Q_OS_WIN
    bool                   queueLarge = false;
#endif
    size_t                 cursor  = 0;
    Buffer*                pending = nullptr;
    Buffer*                batch   = nullptr;
    std::atomic_bool       failed{ false };
    QThreadPool            writers;
#ifdef Q_OS_LINUX
    // On a dual-core server the extra copies and writer threads compete with
    // the decoder. Keep synchronous writes when both CPUs are already needed.
    const bool queueWrites = QThread::idealThreadCount () > 2;
#else
    static constexpr bool queueWrites = true;
#endif
    Extractor ( const Archive& a, const QString& dir, const Engine& e )
        : archive ( a )
        , stage ( dir )
        , sink ( e )
    {
        writers.setMaxThreadCount ( std::clamp ( e.threads > 0 ? e.threads : QThread::idealThreadCount (), 1, 16 ) );
    }
    bool createFile ( QFile& file, const Entry& item ) const
    {
        const auto flags =
            ( mapOutput ? QIODevice::ReadWrite : QIODevice::WriteOnly ) | QIODevice::NewOnly | QIODevice::Unbuffered;
#ifdef Q_OS_LINUX
        // Supply the mode to open(2) so umask still applies, without a chmod window.
        if ( item.tarPermissions )
            return file.open ( flags, item.tarPermissions );
#endif
        if ( !file.open ( flags ) )
            return false;
#ifdef Q_OS_WIN
        if ( sink.engine.preallocate )
            reserveOutput ( file, item.size );
#elif !defined( Q_OS_LINUX )
        Q_UNUSED ( item )
#endif
        return true;
    }
    static bool finish ( QFile& file, const Entry& item )
    {
        if ( !file.isOpen () || !file.flush () )
            return false;
        if ( item.modifiedMs
             && !file.setFileTime (
                 QDateTime::fromMSecsSinceEpoch ( item.modifiedMs ),
                 QFileDevice::FileModificationTime
             ) )
            return false;
        file.close ();
        return file.error () == QFileDevice::NoError;
    }
    void flushBatch ()
    {
        if ( !batch )
            return;
        writers.start (
            [ this, buffer = batch ]
            {
                QSemaphoreReleaser release ( buffer->available );
                const auto&        data = buffer->data;
                try
                {
                    qsizetype offset = 0;
                    for ( const Entry* entry : std::as_const ( buffer->items ) )
                    {
                        if ( failed )
                            return;
                        const auto p = data.constData () + offset;
#ifdef Q_OS_WIN
                        writeData ( stage + '/' + entry->path, p, *entry );
#else
                        QFile file ( stage + '/' + entry->path );
                        if ( !createFile ( file, *entry ) || file.write ( p, entry->size ) != entry->size
                             || !finish ( file, *entry ) )
                            failed = true;
#endif
                        offset += entry->size;
                    }
                }
                catch ( ... )
                {
                    failed = true;
                }
            }
        );
        batch = nullptr;
    }
    HRESULT WINAPI SetTotal ( UINT64 ) override
    {
        return S_OK;
    }
    HRESULT WINAPI SetCompleted ( const UINT64* n ) override
    {
        try
        {
            const auto& e = sink.engine;
            if ( e.cancelled && e.cancelled () )
                return E_ABORT;
            if ( n && archive.unpacked && e.progress )
            {
                int p = int ( 100.0 * std::min ( *n, UINT64 ( archive.unpacked ) ) / archive.unpacked );
                if ( p != percent )
                    e.progress ( percent = p, "正在解压 " + archive.format );
            }
            return S_OK;
        }
        catch ( ... )
        {
            return E_FAIL;
        }
    }
    bool           selectionMode = false;
    bool           skippedItem   = false;
    UINT           activeIndex   = 0;
    HRESULT WINAPI GetStream ( UINT i, Output** out, INT mode ) override
    {
        *out = nullptr;
        try
        {
            if ( failed || ( !selectionMode && i != next ) || i >= archive.entries.size () || sink.file.isOpen () )
                return E_FAIL;
            if ( sink.engine.cancelled && sink.engine.cancelled () )
                return E_ABORT;
            if ( selectionMode && mode != 0 )
            {
                skippedItem = true;
                return S_OK;
            }
            if ( mode )
                return E_FAIL;
            skippedItem        = false;
            activeIndex        = i;
            const auto&   item = archive.entries.at ( i );
            const QString path = stage + '/' + item.path;
            if ( item.folder )
            {
                directory ( path );
                return S_OK;
            }
            if ( !sink.cache )
            {
                if ( item.path.contains ( '/' ) )
                    directory ( path.left ( path.lastIndexOf ( '/' ) ) );
                if ( queueWrites && archive.files >= 16 && sink.engine.threads != 1 && sink.engine.memoryMiB >= 96
                     && item.size >= 0 && item.size <= 2 * 1024 * 1024 )
                {
                    if ( batch && batch->data.size () + item.size > 2 * 1024 * 1024 )
                        flushBatch ();
                    if ( !batch )
                    {
                        batch = &buffers[ cursor++ % buffers.size () ];
                        batch->available.acquire ();
                        batch->data.resize ( 0 );
                        batch->items.clear ();
                    }
                    pending         = batch;
                    sink.cache      = &pending->data;
                    sink.cacheLimit = pending->data.size () + item.size;
                    if ( item.size >= 64 * 1024 )
                        pending->data.reserve ( sink.cacheLimit );
                }
                else
                {
                    sink.file.setFileName ( path );
                    if ( !createFile ( sink.file, item ) )
                        return E_FAIL;
#ifdef Q_OS_WIN
                    if ( queueLarge )
                        sink.writer = std::make_unique<LargeWriter> ( sink.file );
#endif
                }
            }
            sink.left = item.size;
            sink.AddRef ();
            *out = &sink;
            return S_OK;
        }
        catch ( ... )
        {
            return E_FAIL;
        }
    }
    HRESULT WINAPI PrepareOperation ( INT mode ) override
    {
        return ( mode == 0 || ( selectionMode && ( mode == 1 || mode == 2 ) ) ) ? S_OK : E_FAIL;
    }
    HRESULT WINAPI SetOperationResult ( INT result ) override
    {
        // 7-Zip reports data and CRC errors per item, even when Extract succeeds.
        if ( selectionMode && skippedItem )
        {
            skippedItem = false;
            return result ? E_FAIL : S_OK;
        }
        const UINT idx = selectionMode ? activeIndex : next;
        if ( result || idx >= archive.entries.size () )
            return E_FAIL;
        try
        {
            const auto& item = archive.entries.at ( idx );
#ifdef Q_OS_WIN
            if ( sink.writer && !sink.writer->finish () )
                return E_FAIL;
#endif
            if ( !item.folder && sink.left > 0 )
                return E_FAIL;
            if ( pending )
            {
                if ( pending->data.size () != sink.cacheLimit )
                    return E_FAIL;
                pending->items.append ( &item );
                pending    = nullptr;
                sink.cache = nullptr;
                // Adjacent tiny files usually share a directory. Dispatch them
                // together so independent writers work in different directories.
                if ( batch->items.size () >= 32 || batch->data.size () >= 256 * 1024 )
                    flushBatch ();
            }
            else if ( !item.folder && !sink.cache && !finish ( sink.file, item ) )
                return E_FAIL;
            ++next;
            return S_OK;
        }
        catch ( ... )
        {
            return E_FAIL;
        }
    }
};
struct TestCallback final : Local<Callback, 6, 0x20>
{
    const Engine& engine;
    int           percent = -1;
    quint64       total   = 0;
    explicit TestCallback ( const Engine& e, qint64 unpacked )
        : engine ( e )
        , total ( unpacked > 0 ? quint64 ( unpacked ) : 0 )
    {
    }
    HRESULT WINAPI SetTotal ( UINT64 n ) override
    {
        if ( n > 0 )
            total = n;
        return S_OK;
    }
    HRESULT WINAPI SetCompleted ( const UINT64* n ) override
    {
        if ( engine.cancelled && engine.cancelled () )
            return E_ABORT;
        if ( n && total && engine.progress )
        {
            const int p = int ( 100.0 * std::min ( *n, total ) / total );
            if ( p != percent )
                engine.progress ( percent = p, "正在测试压缩包" );
        }
        return S_OK;
    }
    HRESULT WINAPI GetStream ( UINT, Output** out, INT ) override
    {
        *out = nullptr;
        return S_OK;
    }
    HRESULT WINAPI PrepareOperation ( INT ) override
    {
        return S_OK;
    }
    HRESULT WINAPI SetOperationResult ( INT result ) override
    {
        return result ? E_FAIL : S_OK;
    }
};

struct MemoryCallback final : Local<Callback, 6, 0x20>
{
    Sink sink;
    UINT target = 0;
    UINT active = UINT_MAX;
    bool ok     = false;
    MemoryCallback ( const Engine& e, UINT index, QByteArray& out, qint64 limit )
        : sink ( e )
        , target ( index )
    {
        sink.cache      = &out;
        sink.cacheLimit = limit;
        sink.left       = limit;
    }
    HRESULT WINAPI SetTotal ( UINT64 ) override
    {
        return S_OK;
    }
    HRESULT WINAPI SetCompleted ( const UINT64* ) override
    {
        return ( sink.engine.cancelled && sink.engine.cancelled () ) ? E_ABORT : S_OK;
    }
    HRESULT WINAPI GetStream ( UINT i, Output** out, INT mode ) override
    {
        *out   = nullptr;
        active = i;
        if ( mode != 0 || i != target )
            return S_OK;
        sink.AddRef ();
        *out = &sink;
        return S_OK;
    }
    HRESULT WINAPI PrepareOperation ( INT mode ) override
    {
        // 7-Zip calls PrepareOperation(kSkip=2) for preceding items in a solid block.
        return ( mode == 0 || mode == 1 || mode == 2 ) ? S_OK : E_FAIL;
    }
    HRESULT WINAPI SetOperationResult ( INT result ) override
    {
        if ( active == target )
            ok = ( result == 0 );
        return result ? E_FAIL : S_OK;
    }
};
} // namespace seven
#ifdef Q_OS_LINUX
using seven::E_ABORT;
using seven::E_FAIL;
using seven::HRESULT;
using seven::S_OK;
using seven::UINT;
#endif

bool testSeven ( const Archive& a, const Engine& engine, const QString& password )
{
    if ( !a.nativeSeven || engine.forceExternal || !password.isEmpty () )
        return false;
    seven::Session session;
    if ( !session.open ( a ) )
        return false;
    seven::TestCallback callback ( engine, a.unpacked );
    const HRESULT       hr = session.reader->Extract ( nullptr, UINT_MAX, 1, &callback );
    if ( hr == E_ABORT || ( engine.cancelled && engine.cancelled () ) )
        throw Error{ "已取消", {}, Error::Cancelled };
    if ( hr != S_OK || !session.clean () )
        throw Error{ "压缩包校验失败，数据可能已损坏。", a.path };
    return true;
}

bool previewSeven (
    const Archive& a,
    const Entry&   entry,
    const Engine&  engine,
    QByteArray&    out,
    const QString& password
)
{
    if ( !a.nativeSeven || engine.forceExternal || !password.isEmpty () )
        return false;
    const auto it = a.index.constFind ( entry.path );
    if ( it == a.index.cend () )
        return false;
    const int idx = *it;
    if ( entry.synthetic || entry.folder || entry.size < 0 || entry.size > Engine::previewLimit )
        return false;
    seven::Session session;
    if ( !session.open ( a ) )
        return false;
    out.clear ();
    if ( entry.size > 0 )
        out.reserve ( entry.size );
    seven::MemoryCallback callback ( engine, UINT ( idx ), out, entry.size );
    const UINT            target = UINT ( idx );
    const HRESULT         hr     = session.reader->Extract ( &target, 1, 0, &callback );
    if ( hr == E_ABORT || ( engine.cancelled && engine.cancelled () ) )
        throw Error{ "已取消", {}, Error::Cancelled };
    if ( hr != S_OK || !callback.ok || out.size () != entry.size || !session.clean () )
        throw Error{ "读取或校验预览内容失败。", entry.path };
    return true;
}

bool readSeven ( Archive& a, const Engine& engine )
{
    seven::Session session;
    if ( !session.open ( a ) )
        return false;
    Archive candidate = a;
    if ( !session.list ( candidate, engine ) )
        return false;
    candidate.nativeSeven = true;
    a                     = std::move ( candidate );
    return true;
}

// Accelerate single-member gzip only when both the declared output size
// and the compressed input fit the configured workspace. The 7-Zip handler
// handles optional header CRCs, concatenated streams and oversized inputs.
bool decodeGzip ( const Archive& a, seven::Session& session, const Engine& engine, QByteArray& out )
{
    constexpr qint64 MiB  = 1024 * 1024;
    const auto&      item = a.entries.constFirst ();
    if ( session.format.id != 0xef || item.size <= 0 || a.size < 18
         || item.size > std::min<qint64> ( 128, engine.memoryMiB / 2 ) * MiB || a.size > 128 * MiB )
        return false;
    auto&      file = session.source.input;
    const auto data = file.map ( 0, a.size );
    if ( !data || ( data[ 3 ] & 2 ) )
        return false;
    const std::unique_ptr<libdeflate_decompressor, decltype ( &libdeflate_free_decompressor )> codec (
        libdeflate_alloc_decompressor (),
        libdeflate_free_decompressor
    );
    if ( !codec )
        return false;
    out.resizeForOverwrite ( item.size );
    size_t     consumed = 0;
    const auto result   = libdeflate_gzip_decompress_ex (
        codec.get (),
        data,
        size_t ( a.size ),
        out.data (),
        size_t ( item.size ),
        &consumed,
        nullptr
    );
    if ( engine.cancelled && engine.cancelled () )
        throw Error{ "已取消", {}, Error::Cancelled };
    if ( result == LIBDEFLATE_SUCCESS && consumed == size_t ( a.size ) )
        return true;
    out.clear ();
    return false;
}

bool readTarMemory ( const Archive& a, Archive& inner, const Engine& engine )
{
    if ( !a.nativeSeven || a.entries.size () != 1 || a.entries.front ().folder || engine.threads )
        return false;
    const auto&  item  = a.entries.constFirst ();
    const qint64 limit = std::min<qint64> ( 128, engine.memoryMiB / 2 ) * 1024 * 1024;
    if ( limit <= 0 || item.size > limit || ( item.size < 0 && a.size > limit / 4 ) )
        return false;
    const QString    unused;
    seven::Extractor callback ( a, unused, engine );
    seven::Session   session;
    if ( !session.open ( a ) || !session.format.stream )
        return false;
    QByteArray bytes;
    if ( !decodeGzip ( a, session, engine, bytes ) )
    {
        if ( item.size > 0 )
            bytes.reserve ( item.size );
        callback.sink.cache      = &bytes;
        callback.sink.cacheLimit = limit;
        const HRESULT hr         = session.reader->Extract ( nullptr, UINT_MAX, 0, &callback );
        if ( hr == E_ABORT || ( engine.cancelled && engine.cancelled () ) )
            throw Error{ "已取消", {}, Error::Cancelled };
        if ( callback.sink.overflow )
            return false;
        if ( hr != S_OK || callback.next != 1 || !session.clean () )
            throw Error{ "解压 TAR 数据或校验失败。", a.path };
    }
    if ( bytes.isEmpty () )
        return false;
    unchanged ( a );
    inner.path = a.path;
    // Publish only complete, checked data. The external TAR reader can reuse
    // it if the in-process handler declines the inner archive.
    inner.tarData = std::move ( bytes );
    if ( !readSeven ( inner, engine ) )
        return false;
    indexEntries ( inner );
    return true;
}

bool unpackSeven (
    const Archive&     a,
    const QString&     stage,
    const Engine&      engine,
    int&               blocks,
    const QStringList& selected,
    const QString&     password
)
{
    if ( !password.isEmpty () )
        return false;
    Archive current;
    current.path = a.path;
    seven::Extractor callback ( a, stage, engine );
    seven::Session   session;
    if ( !session.open ( a ) )
        return false;
    if ( !session.list ( current, engine ) )
        throw Error{ "无法核对压缩目录，请重新打开。" };
    const auto count = current.entries.size ();
    if ( count > a.entries.size () || ( count < a.entries.size () && !a.entries.at ( count ).synthetic ) )
        throw Error{ "压缩包已更改，请重新打开。" };
    for ( qsizetype i = 0; i < count; ++i )
    {
        const auto &old = a.entries.at ( i ), &item = current.entries.at ( i );
        if ( item.path != old.path || item.folder != old.folder || item.crc != old.crc
#ifdef Q_OS_LINUX
             || item.tarPermissions != old.tarPermissions
#endif
             || ( !item.folder && item.size != old.size ) )
            throw Error{ "压缩包已更改，请重新打开。" };
    }
    std::vector<UINT> pick;
    if ( !selected.isEmpty () )
    {
        QSet<UINT> seen;
        auto       addSubtree = [ & ] ( auto&& self, int idx ) -> void
        {
            if ( idx < 0 || idx >= count || seen.contains ( UINT ( idx ) ) )
                return;
            seen.insert ( UINT ( idx ) );
            pick.push_back ( UINT ( idx ) );
            const auto& e = a.entries.at ( idx );
            if ( e.folder )
                for ( int child : a.children.value ( e.path ) )
                    self ( self, child );
        };
        for ( const auto& name : selected )
            addSubtree ( addSubtree, a.index.value ( name, -1 ) );
        std::sort ( pick.begin (), pick.end () );
        if ( pick.empty () )
            return false;
        callback.selectionMode = true;
    }
    if ( engine.progress )
        engine.progress ( 0, "正在解压 " + a.format );
    QByteArray     inflated;
    HRESULT        status = S_OK;
    seven::Output* output = nullptr;
    bool           opened = false;
    auto           write  = [ & ] ( int i, const char* data, size_t n, bool last, qint64 offset = -1 )
    {
        if ( !opened )
        {
            const auto openedStream = callback.GetStream ( UINT ( i ), &output, 0 );
            if ( openedStream == E_ABORT )
                throw Error{ "已取消", {}, Error::Cancelled };
            if ( openedStream != S_OK )
                throw Error{ "无法创建解压项目。", a.entries.at ( i ).path };
            opened = true;
        }
        if ( offset >= 0 && !callback.sink.file.seek ( offset ) )
            throw Error{ "无法定位解压文件。", a.entries.at ( i ).path };
        if ( n )
        {
            const auto written = output ? output->Write ( data, UINT ( n ), nullptr ) : E_FAIL;
            if ( written == E_ABORT )
                throw Error{ "已取消", {}, Error::Cancelled };
            if ( written != S_OK )
                throw Error{ "写入文件失败。", a.entries.at ( i ).path };
        }
        if ( last )
        {
            if ( output )
                output->Release ();
            output = nullptr;
            opened = false;
            if ( callback.SetOperationResult ( 0 ) != S_OK )
                throw Error{ "写入文件失败。", a.entries.at ( i ).path };
        }
    };
    if ( pick.empty () )
    {
        callback.precreateDirectories ();
        blocks = decodeSevenBlocks (
            a,
            engine,
            write,
            [ & ] ( qint64 offset, const char* data, size_t n )
            {
                if ( data )
                    write ( 0, data, n, false, offset );
                else
                {
                    auto& sink = callback.sink;
                    if ( !opened || offset < 0 || n > size_t ( a.unpacked ) || offset > a.unpacked - qint64 ( n )
                         || qint64 ( n ) > sink.left )
                        throw Error{ "映射写入越界。", a.path };
                    sink.left -= qint64 ( n );
                }
            },
            [ & ] () -> QFile*
            {
#ifdef Q_OS_WIN
                // Never extend an existing user file. GetStream opens a new file in
                // the private staging directory; the normal commit still checks it.
                if ( !engine.preallocate || stage.startsWith ( "//" ) )
                    return nullptr;
                const QStorageInfo volume ( stage );
                if ( volume.fileSystemType () != "NTFS"
                     || GetDriveTypeW ( qUtf16Printable ( QDir::toNativeSeparators ( volume.rootPath () ) ) )
                            != DRIVE_FIXED )
                    return nullptr;
                callback.mapOutput = true;
                write ( 0, nullptr, 0, false );
                auto&       file = callback.sink.file;
                const DWORD attrs =
                    GetFileAttributesW ( qUtf16Printable ( QDir::toNativeSeparators ( file.fileName () ) ) );
                if ( attrs == INVALID_FILE_ATTRIBUTES
                     || ( attrs
                          & ( FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_REPARSE_POINT
                              | FILE_ATTRIBUTE_SPARSE_FILE ) ) )
                    return nullptr;
                if ( file.resize ( a.unpacked ) )
                    return &file;
#endif
                return nullptr;
            }
        );
    }
    if ( blocks )
        status = S_OK;
    else if ( pick.empty () && count == 1 && decodeGzip ( a, session, engine, inflated ) )
    {
        seven::Output* out = nullptr;
        status             = callback.GetStream ( 0, &out, 0 );
        if ( out )
        {
            status = out->Write ( inflated.constData (), UINT ( inflated.size () ), nullptr );
            out->Release ();
            if ( status == S_OK )
                status = callback.SetOperationResult ( 0 );
        }
    }
    else if ( !pick.empty () )
        status = session.reader->Extract ( pick.data (), UINT ( pick.size () ), 0, &callback );
    else
    {
#ifdef Q_OS_WIN
        callback.queueLarge = count == 1 && a.format == "7z" && a.method.startsWith ( "LZMA2" )
                           && a.unpacked >= 256 * 1024 * 1024 && engine.memoryMiB >= 32 && engine.threads != 1
                           && QThread::idealThreadCount () >= 4;
#endif
        status = session.reader->Extract ( nullptr, UINT_MAX, 0, &callback );
#ifdef Q_OS_WIN
        // A handler can abort without SetOperationResult. Join before
        // accessing the file again, even just for its name on error.
        callback.sink.writer.reset ();
#endif
    }
    if ( status == S_OK )
        callback.flushBatch ();
    callback.writers.waitForDone ();
    if ( status == E_ABORT || ( engine.cancelled && engine.cancelled () ) )
        throw Error{ "已取消", {}, Error::Cancelled };
    const UINT expectedCount = pick.empty () ? UINT ( count ) : UINT ( pick.size () );
    if ( callback.failed || status != S_OK || callback.next != expectedCount || !session.clean () )
        throw Error{ "解压、CRC 校验或写入失败。", callback.sink.file.fileName () };
    return true;
}
} // namespace az::detail
