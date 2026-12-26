// clang-format off
#include <windows.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
// clang-format on

namespace
{
std::atomic<long> objects{};
HMODULE           module{};
constexpr GUID    id ( unsigned n )
{
    return { 0x830ae299, 0x4fad, 0x45e0, { 0x8f, 0xdb, 0xa5, 0x03, 0xda, 0xca, 0x99, static_cast<BYTE> ( n ) } };
}
enum Kind
{
    Root = 1,
    View,
    Preview,
    Smart,
    Here,
    Named,
    Check,
    Pack,
    QuickZip,
    Quick7z,
    End
};
struct Action
{
    PCWSTR title, option;
};
constexpr Action actions[] = {
    {},
    { L"AstraZip", L"" },
    { L"用 AstraView 查看图片", L"" },
    { L"预览压缩包", L"--browse" },
    { L"智能解压", L"--smart" },
    { L"解压到当前文件夹", L"--here" },
    { L"解压到同名文件夹", L"--named" },
    { L"测试压缩包", L"--check" },
    { L"添加到压缩包…", L"--pack" },
    { L"快速压缩为 ZIP", L"--quick-zip" },
    { L"快速压缩为 7z", L"--quick-7z" }
};
static_assert ( std::size ( actions ) == End );

template <class Interface, class Derived>
struct Object : Interface
{
    std::atomic<ULONG> refs{ 1 };
    Object ()
    {
        ++objects;
    }
    ~Object ()
    {
        --objects;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface ( REFIID iid, void** out ) override
    {
        if ( !out )
            return E_POINTER;
        *out = nullptr;
        if ( iid != IID_IUnknown && iid != __uuidof ( Interface ) )
            return E_NOINTERFACE;
        *out = static_cast<Interface*> ( this );
        AddRef ();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef () override
    {
        return ++refs;
    }
    ULONG STDMETHODCALLTYPE Release () override
    {
        ULONG n = --refs;
        if ( !n )
            delete static_cast<Derived*> ( this );
        return n;
    }
};

std::wstring executable ( Kind kind )
{
    std::wstring path ( 32768, L'\0' );
    DWORD        len = GetModuleFileNameW ( module, path.data (), DWORD ( path.size () ) );
    if ( !len || len >= path.size () )
        return {};
    path.resize ( len );
    const auto pos = path.find_last_of ( L'\\' );
    if ( pos == path.npos )
        return {};
    path.resize ( pos + 1 );
    return path + ( kind == View ? L"AstraView.exe" : L"AstraZip.exe" );
}

bool matches ( Kind kind, PCWSTR path, bool directory )
{
    if ( kind == Root || kind >= Pack )
        return true;
    if ( directory )
        return kind == View;
    constexpr std::wstring_view archives =
        L" zip 7z rar alz egg asar uue uu z01 zipx tar gz tgz bz2 tbz tbz2 xz txz zst tzst lzma lzh arj cab "
        L"001 iso wim esd dmg vhd vhdx vdi jar apk epub cbz cbr deb rpm xar cpio ar ";
    constexpr std::wstring_view images =
        L" bmp gif jpg jpeg jpe jfif png apng webp tif tiff ico svg svgz avif heic heif jxr wdp hdp dds bpg "
        L"psd psb clip tga pbm pgm ppm xbm xpm avifs qoi jxl jp2 j2k jpc j2c pcx exr "
        L"dng cr2 cr3 arw nef zip cbz 7z cb7 rar cbr tar cbt ";
    auto ext = PathFindExtensionW ( path );
    if ( !*ext || wcslen ( ext ) > 8 )
        return false;
    std::wstring token = L" ";
    for ( ++ext; *ext; ++ext )
    {
        if ( *ext == L' ' )
            return false;
        token += ( *ext >= L'A' && *ext <= L'Z' ) ? *ext + 32 : *ext;
    }
    return ( kind == View ? images : archives ).contains ( token + L" " );
}

// Absolute filesystem paths cannot contain double quotes. Double any trailing
// separators before the closing quote (drive and UNC roots).
HRESULT selection ( Kind kind, IShellItemArray* items, bool slow, std::wstring* cmd )
{
    DWORD count = 0;
    if ( !items || FAILED ( items->GetCount ( &count ) ) || !count || ( kind == Preview && count != 1 ) )
        return S_FALSE;
    if ( !slow && count > 16 )
        return E_PENDING;
    for ( DWORD i = 0; i < count; ++i )
    {
        IShellItem* item = nullptr;
        HRESULT     hr   = items->GetItemAt ( i, &item );
        if ( FAILED ( hr ) )
            return hr;
        SFGAOF attrs = 0;
        hr           = item->GetAttributes ( SFGAO_FILESYSTEM | SFGAO_FOLDER | SFGAO_STREAM, &attrs );
        PWSTR raw    = nullptr;
        if ( SUCCEEDED ( hr ) && ( attrs & SFGAO_FILESYSTEM ) )
            hr = item->GetDisplayName ( SIGDN_FILESYSPATH, &raw );
        item->Release ();
        std::unique_ptr<wchar_t, decltype ( &CoTaskMemFree )> path ( raw, CoTaskMemFree );
        if ( FAILED ( hr ) || !raw || !*raw || wcschr ( raw, L'"' )
             || !matches ( kind, raw, ( attrs & SFGAO_FOLDER ) && !( attrs & SFGAO_STREAM ) ) )
            return S_FALSE;
        if ( cmd )
        {
            *cmd += L" \"";
            *cmd += raw;
            const auto end = cmd->find_last_not_of ( L'\\' );
            cmd->append ( cmd->size () - end - 1, L'\\' );
            *cmd += L'"';
            if ( cmd->size () >= 32767 )
                return HRESULT_FROM_WIN32 ( ERROR_FILENAME_EXCED_RANGE );
        }
    }
    return S_OK;
}

struct Command final : Object<IExplorerCommand, Command>
{
    Kind kind;
    explicit Command ( Kind k )
        : kind ( k )
    {
    }
    HRESULT STDMETHODCALLTYPE GetTitle ( IShellItemArray*, PWSTR* title ) override
    {
        return title ? SHStrDupW ( actions[ kind ].title, title ) : E_POINTER;
    }
    HRESULT STDMETHODCALLTYPE GetIcon ( IShellItemArray*, PWSTR* icon ) override
    try
    {
        if ( !icon )
            return E_POINTER;
        *icon           = nullptr;
        const auto file = executable ( kind );
        if ( file.empty () )
            return E_FAIL;
        return SHStrDupW ( ( L"\"" + file + L"\",0" ).c_str (), icon );
    }
    catch ( ... )
    {
        return E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetToolTip ( IShellItemArray*, PWSTR* s ) override
    {
        if ( s )
            *s = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalName ( GUID* guid ) override
    {
        if ( !guid )
            return E_POINTER;
        *guid = id ( kind );
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetState ( IShellItemArray* items, BOOL slow, EXPCMDSTATE* state ) override
    try
    {
        if ( !state )
            return E_POINTER;
        *state     = ECS_HIDDEN;
        HRESULT hr = selection ( kind, items, slow, nullptr );
        if ( hr == S_OK )
            *state = ECS_ENABLED;
        return hr == E_PENDING ? hr : S_OK;
    }
    catch ( ... )
    {
        return E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE Invoke ( IShellItemArray* items, IBindCtx* ) override
    try
    {
        if ( kind == Root )
            return E_NOTIMPL;
        auto file = executable ( kind );
        if ( file.empty () )
            return E_FAIL;
        auto line = L"\"" + file + L"\" ";
        line += actions[ kind ].option;
        line += L" --";
        HRESULT hr = selection ( kind, items, true, &line );
        if ( hr != S_OK )
            return hr == S_FALSE ? E_INVALIDARG : hr;
        STARTUPINFOW        si{ sizeof ( si ) };
        PROCESS_INFORMATION pi{};
        const auto          folder = file.substr ( 0, file.find_last_of ( L'\\' ) + 1 );
        if ( !CreateProcessW (
                 file.c_str (),
                 line.data (),
                 nullptr,
                 nullptr,
                 FALSE,
                 0,
                 nullptr,
                 folder.c_str (),
                 &si,
                 &pi
             ) )
            return HRESULT_FROM_WIN32 ( GetLastError () );
        CloseHandle ( pi.hThread );
        CloseHandle ( pi.hProcess );
        return S_OK;
    }
    catch ( ... )
    {
        return E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE GetFlags ( EXPCMDFLAGS* flags ) override
    {
        if ( !flags )
            return E_POINTER;
        *flags = kind == Root ? ECF_HASSUBCOMMANDS : ECF_DEFAULT;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumSubCommands ( IEnumExplorerCommand** out ) override;
};

struct Children final : Object<IEnumExplorerCommand, Children>
{
    ULONG                     pos = Preview;
    HRESULT STDMETHODCALLTYPE Next ( ULONG count, IExplorerCommand** out, ULONG* fetched ) override
    {
        if ( fetched )
            *fetched = 0;
        if ( !out || ( !fetched && count != 1 ) )
            return E_POINTER;
        ULONG n = 0;
        while ( n < count && pos < End )
        {
            auto cmd = new ( std::nothrow ) Command ( Kind ( pos ) );
            if ( !cmd )
            {
                pos -= n;
                while ( n )
                    out[ --n ]->Release ();
                return E_OUTOFMEMORY;
            }
            out[ n++ ] = cmd;
            ++pos;
        }
        if ( fetched )
            *fetched = n;
        return n == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip ( ULONG count ) override
    {
        if ( count > End - pos )
        {
            pos = End;
            return S_FALSE;
        }
        pos += count;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset () override
    {
        pos = Preview;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone ( IEnumExplorerCommand** out ) override
    {
        if ( !out )
            return E_POINTER;
        auto copy = new ( std::nothrow ) Children;
        if ( copy )
            copy->pos = pos;
        *out = copy;
        return copy ? S_OK : E_OUTOFMEMORY;
    }
};
HRESULT Command::EnumSubCommands ( IEnumExplorerCommand** out )
{
    if ( !out )
        return E_POINTER;
    *out = nullptr;
    if ( kind != Root )
        return E_NOTIMPL;
    *out = new ( std::nothrow ) Children;
    return *out ? S_OK : E_OUTOFMEMORY;
}

struct Factory final : Object<IClassFactory, Factory>
{
    Kind kind;
    explicit Factory ( Kind k )
        : kind ( k )
    {
    }
    HRESULT STDMETHODCALLTYPE CreateInstance ( IUnknown* outer, REFIID iid, void** out ) override
    {
        if ( !out )
            return E_POINTER;
        *out = nullptr;
        if ( outer )
            return CLASS_E_NOAGGREGATION;
        auto cmd = new ( std::nothrow ) Command ( kind );
        if ( !cmd )
            return E_OUTOFMEMORY;
        HRESULT hr = cmd->QueryInterface ( iid, out );
        cmd->Release ();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer ( BOOL lock ) override
    {
        objects += lock ? 1 : -1;
        return S_OK;
    }
};
} // namespace
BOOL WINAPI DllMain ( HMODULE h, DWORD reason, LPVOID )
{
    if ( reason == DLL_PROCESS_ATTACH )
        module = h;
    return TRUE;
}
extern "C" __declspec ( dllexport ) HRESULT WINAPI DllCanUnloadNow ()
{
    return objects == 0 ? S_OK : S_FALSE;
}
extern "C" __declspec ( dllexport ) HRESULT WINAPI DllGetClassObject ( REFCLSID cls, REFIID iid, void** out )
{
    if ( !out )
        return E_POINTER;
    *out = nullptr;
    if ( cls != id ( Root ) && cls != id ( View ) )
        return CLASS_E_CLASSNOTAVAILABLE;
    auto factory = new ( std::nothrow ) Factory ( cls == id ( Root ) ? Root : View );
    if ( !factory )
        return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface ( iid, out );
    factory->Release ();
    return hr;
}
