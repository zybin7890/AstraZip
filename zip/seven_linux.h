#pragma once
#include <QCoreApplication>
#include <QLibrary>

// Linux ABI of the official 7-Zip plugin, v23 and newer. Keep these names
// private to the adapter. Legacy p7zip has a different IUnknown vtable.
#define WINAPI
namespace az::detail::seven
{
using BYTE    = quint8;
using INT     = qint32;
using UINT    = quint32;
using ULONG   = quint32;
using DWORD   = quint32;
using PROPID  = quint32;
using INT64   = qint64;
using UINT64  = quint64;
using HRESULT = qint32;
struct GUID
{
    quint32 a;
    quint16 b, c;
    quint8  d[ 8 ];
    bool    operator== ( const GUID& ) const = default;
};
using REFIID = const GUID&;
constexpr GUID    IID_IUnknown{ 0, 0, 0, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
constexpr HRESULT S_OK = 0, E_NOINTERFACE = HRESULT ( 0x80004002 ), E_ABORT = HRESULT ( 0x80004004 ),
                  E_FAIL                  = HRESULT ( 0x80004005 );
constexpr DWORD   FILE_ATTRIBUTE_READONLY = 1, FILE_ATTRIBUTE_HIDDEN = 2, FILE_ATTRIBUTE_SYSTEM = 4,
                  FILE_ATTRIBUTE_ARCHIVE = 32, FILE_ATTRIBUTE_REPARSE_POINT = 0x400;
struct IUnknown
{
    virtual HRESULT QueryInterface ( REFIID, void** ) = 0;
    virtual ULONG   AddRef ()                         = 0;
    virtual ULONG   Release ()                        = 0;
};
enum : quint16
{
    VT_EMPTY    = 0,
    VT_BSTR     = 8,
    VT_BOOL     = 11,
    VT_UI4      = 19,
    VT_UI8      = 21,
    VT_FILETIME = 64
};
struct ULARGE_INTEGER
{
    quint64 QuadPart;
};
struct PROPVARIANT
{
    quint16 vt, reserved[ 3 ];
    union
    {
        quint32        ulVal;
        ULARGE_INTEGER uhVal;
        short          boolVal;
        wchar_t*       bstrVal;
        struct
        {
            quint32 dwLowDateTime, dwHighDateTime;
        } filetime;
    };
};
static_assert ( sizeof ( PROPVARIANT ) == 16 && sizeof ( GUID ) == 16 );

struct Module
{
    QLibrary library;
    HRESULT ( *clear ) ( PROPVARIANT* ) = nullptr;
    UINT ( *length ) ( const wchar_t* ) = nullptr;
    bool compatible                     = false;
    Module ()
    {
        // Debian installs binaries in usr/bin and the plugin in usr/lib/7zip.
        // Never inspect the working directory, PATH or an archive's directory.
        const QDir    bin ( QCoreApplication::applicationDirPath () );
        const QString local = QDir::cleanPath ( bin.filePath ( "../lib/7zip/7z.so" ) );
        library.setFileName (
            bin.dirName () == "bin" && QFileInfo ( local ).isFile () ? local : QStringLiteral ( "/usr/lib/7zip/7z.so" )
        );
        if ( !library.load () )
            return;
        clear            = reinterpret_cast<decltype ( clear )> ( library.resolve ( "VariantClear" ) );
        length           = reinterpret_cast<decltype ( length )> ( library.resolve ( "SysStringLen" ) );
        using PropertyFn = HRESULT ( * ) ( PROPID, PROPVARIANT* );
        auto get         = reinterpret_cast<PropertyFn> ( library.resolve ( "GetModuleProp" ) );
        if ( !clear || !length || !get )
            return;
        PROPVARIANT abi{}, version{};
        compatible = get ( 0, &abi ) == S_OK && abi.vt == VT_UI4 && abi.ulVal == 0 && get ( 1, &version ) == S_OK
                  && version.vt == VT_UI4 && ( version.ulVal >> 16 ) >= 23;
        clear ( &abi );
        clear ( &version );
    }
};
inline Module& module ()
{
    static Module instance;
    return instance;
}
inline UINT SysStringLen ( const wchar_t* s )
{
    return module ().length ( s );
}
inline void PropVariantClear ( PROPVARIANT* v )
{
    module ().clear ( v );
}
} // namespace az::detail::seven
