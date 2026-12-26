// clang-format off
#include "registration.h"
#include "provider.h"
#include <shlwapi.h>
#include <shlobj.h>
#include <string>
#include <vector>
// clang-format on

namespace
{
using namespace registration;
const Text classes = L"Software\\Classes\\";
struct Key
{
    HKEY h{};
    ~Key ()
    {
        if ( h )
            RegCloseKey ( h );
    }
};

bool present ( HKEY hive, const Text& path )
{
    Key  key;
    auto rc = RegOpenKeyExW ( hive, path.c_str (), 0, KEY_READ, &key.h );
    return rc != ERROR_FILE_NOT_FOUND && rc != ERROR_PATH_NOT_FOUND;
}
bool equalValue ( HKEY key, const Text& name, const Text& value )
{
    DWORD                type{}, size = DWORD ( ( value.size () + 1 ) * sizeof ( wchar_t ) );
    std::vector<wchar_t> data ( value.size () + 1 );
    return RegQueryValueExW ( key, name.c_str (), nullptr, &type, reinterpret_cast<BYTE*> ( data.data () ), &size )
            == ERROR_SUCCESS
        && type == REG_SZ && size == data.size () * sizeof ( wchar_t )
        && !memcmp ( value.c_str (), data.data (), size );
}
bool pristine ( HKEY key, const Values& values, DWORD children = 0 )
{
    DWORD actual{}, count{};
    if ( RegQueryInfoKeyW (
             key,
             nullptr,
             nullptr,
             nullptr,
             &actual,
             nullptr,
             nullptr,
             &count,
             nullptr,
             nullptr,
             nullptr,
             nullptr
         )
         || actual != children || count != values.size () )
        return false;
    for ( const auto& [ name, value ] : values )
        if ( !equalValue ( key, name, value ) )
            return false;
    return true;
}

struct Registry
{
    bool userExists ( const Text& path ) const
    {
        return present ( HKEY_CURRENT_USER, classes + path );
    }
    bool matches ( const Text& path, const Values& values ) const
    {
        Key key;
        if ( RegOpenKeyExW ( HKEY_CURRENT_USER, ( classes + path ).c_str (), 0, KEY_READ, &key.h ) )
            return false;
        for ( const auto& [ name, value ] : values )
            if ( !equalValue ( key.h, name, value ) )
                return false;
        return true;
    }
    bool occupied ( const Text& ext, const Text& link, const Text& cls ) const
    {
        if ( userExists ( link ) || userExists ( cls ) || present ( HKEY_CLASSES_ROOT, cls )
             || present ( HKEY_CLASSES_ROOT, link )
             || present ( HKEY_CLASSES_ROOT, L"SystemFileAssociations\\" + link ) )
            return true;
        // Also respect the effective ProgID, including per-user Open With choices.
        wchar_t value[ 1024 ];
        DWORD   length = std::size ( value );
        HRESULT hr =
            AssocQueryStringW ( ASSOCF_NOTRUNCATE, ASSOCSTR_SHELLEXTENSION, ext.c_str (), thumbnail, value, &length );
        if ( SUCCEEDED ( hr ) )
            return true;
        if ( hr != HRESULT_FROM_WIN32 ( ERROR_NO_ASSOCIATION ) && hr != HRESULT_FROM_WIN32 ( ERROR_FILE_NOT_FOUND )
             && hr != HRESULT_FROM_WIN32 ( ERROR_NOT_FOUND ) && hr != E_FAIL )
            return true;
        DWORD size = sizeof ( value );
        auto  rc   = RegGetValueW ( HKEY_CLASSES_ROOT, ext.c_str (), nullptr, RRF_RT_REG_SZ, nullptr, value, &size );
        if ( rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND )
            return false;
        return rc != ERROR_SUCCESS || present ( HKEY_CLASSES_ROOT, Text ( value ) + L"\\ShellEx\\" + thumbnail );
    }
    bool create ( const Text& path, const Values& values ) const
    {
        Key        key;
        DWORD      disposition{};
        const Text full = classes + path;
        if ( RegCreateKeyExW (
                 HKEY_CURRENT_USER,
                 full.c_str (),
                 0,
                 nullptr,
                 0,
                 KEY_READ | KEY_WRITE,
                 nullptr,
                 &key.h,
                 &disposition
             )
             || disposition != REG_CREATED_NEW_KEY )
            return false;
        Values written;
        for ( const auto& [ name, value ] : values )
        {
            if ( RegSetValueExW (
                     key.h,
                     name.c_str (),
                     0,
                     REG_SZ,
                     reinterpret_cast<const BYTE*> ( value.c_str () ),
                     DWORD ( ( value.size () + 1 ) * 2 )
                 ) )
            {
                if ( pristine ( key.h, written ) )
                    RegDeleteKeyW ( HKEY_CURRENT_USER, full.c_str () );
                return false;
            }
            written.emplace ( name, value );
        }
        return true;
    }
    bool remove ( const Text& path, const Values& values ) const
    {
        Key        key;
        const Text full = classes + path;
        if ( RegOpenKeyExW ( HKEY_CURRENT_USER, full.c_str (), 0, KEY_READ, &key.h ) || !pristine ( key.h, values ) )
            return false;
        return RegDeleteKeyW ( HKEY_CURRENT_USER, full.c_str () ) == ERROR_SUCCESS;
    }
};
} // namespace

namespace AstraThumbnail
{
namespace
{
struct Context
{
    Registry store;
    Text     ext, dll;
    wchar_t  id[ 40 ]{};
    HRESULT  hr = CoInitializeEx ( nullptr, COINIT_APARTMENTTHREADED );
    explicit Context ( Format format )
        : ext ( format == Format::Zip ? L".zip" : L".cbz" )
    {
        if ( FAILED ( hr ) || !StringFromGUID2 ( format == Format::Zip ? zipId : cbzId, id, std::size ( id ) ) )
            return;
        Text path ( 32768, L'\0' );
        auto n = GetModuleFileNameW ( nullptr, path.data (), DWORD ( path.size () ) );
        if ( !n || n >= path.size () )
            return;
        path.resize ( n );
        dll = path.substr ( 0, path.rfind ( L'\\' ) + 1 ) + L"AstraZipThumbnail.dll";
    }
    ~Context ()
    {
        if ( SUCCEEDED ( hr ) )
            CoUninitialize ();
    }
    bool available () const
    {
        const auto attributes = GetFileAttributesW ( dll.c_str () );
        return attributes != INVALID_FILE_ATTRIBUTES && !( attributes & FILE_ATTRIBUTE_DIRECTORY );
    }
    State inspect ()
    {
        if ( dll.empty () )
            return State::Unavailable;
        const auto s = registration::inspect ( store, ext, id, dll );
        return s == State::Off && !available () ? State::Unavailable : s;
    }
};
} // namespace

State state ( Format format )
{
    return Context ( format ).inspect ();
}

Result setEnabled ( Format format, bool enabled )
{
    Context c ( format );
    if ( c.dll.empty () || ( enabled && !c.available () ) )
        return Result::Failed;
    const auto before = c.inspect ();
    const auto result = registration::change ( c.store, enabled, c.ext, c.id, c.dll );
    if ( result == registration::conflict )
        return Result::Conflict;
    if ( result != registration::ok )
        return Result::Failed;
    const bool owned = c.inspect () == State::Owned;
    if ( owned != enabled )
        return Result::Failed;
    if ( ( before == State::Owned ) != owned )
        SHChangeNotify ( SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr );
    return Result::Ok;
}
} // namespace AstraThumbnail
