// clang-format off
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include <string>
// clang-format on
namespace fs = std::filesystem;
using Paths  = std::vector<fs::path>;
#define REQUIRE( x )                                                                                                   \
    do                                                                                                                 \
    {                                                                                                                  \
        if ( !( x ) )                                                                                                  \
        {                                                                                                              \
            std::cerr << "Failed line " << __LINE__ << ": " #x "\n";                                                   \
            return 1;                                                                                                  \
        }                                                                                                              \
    }                                                                                                                  \
    while ( false )

IShellItemArray* items ( const Paths& paths )
{
    std::vector<PCIDLIST_ABSOLUTE> ids;
    for ( auto& path : paths )
    {
        auto pidl = ILCreateFromPathW ( path.c_str () );
        if ( !pidl )
            return nullptr;
        ids.push_back ( pidl );
    }
    IShellItemArray* array = nullptr;
    SHCreateShellItemArrayFromIDLists ( UINT ( ids.size () ), ids.data (), &array );
    for ( auto pidl : ids )
        ILFree ( const_cast<PIDLIST_ABSOLUTE> ( pidl ) );
    return array;
}

bool invoke ( IExplorerCommand* command, const Paths& files, std::wstring option, bool view = false )
{
    auto        array = items ( files );
    EXPCMDSTATE state{};
    if ( !array || command->GetState ( array, TRUE, &state ) != S_OK || state != ECS_ENABLED )
        return false;
    auto hr = command->Invoke ( array, nullptr );
    array->Release ();
    if ( hr != S_OK )
        return false;
    for ( int n = 0; n < 500 && !fs::exists ( "received" ); ++n )
        Sleep ( 10 );
    std::ifstream f ( "received", std::ios::binary );
    if ( !f )
        return false;
    std::wstring expected = view ? L"AstraView.exe\n" : L"AstraZip.exe\n" + option + L"\n";
    expected += L"--\n";
    for ( auto& file : files )
        expected += file.wstring () + L"\n";
    std::string bytes ( ( std::istreambuf_iterator<char> ( f ) ), {} );
    f.close ();
    fs::remove ( "received" );
    return bytes == std::string ( reinterpret_cast<const char*> ( expected.data () ), expected.size () * 2 );
}

int main ()
{
    int  argc;
    auto args = CommandLineToArgvW ( GetCommandLineW (), &argc );
    REQUIRE ( args && argc >= 2 );
    const auto self = fs::path ( args[ 0 ] );
    if ( self.filename () == L"AstraZip.exe" || self.filename () == L"AstraView.exe" )
    {
        std::wstring report = self.filename ().wstring () + L"\n";
        for ( int i = 1; i < argc; ++i )
            report += std::wstring ( args[ i ] ) + L"\n";
        std::ofstream f ( "receiving", std::ios::binary );
        f.write ( reinterpret_cast<const char*> ( report.data () ), report.size () * 2 );
        f.close ();
        fs::rename ( "receiving", "received" );
        return 0;
    }
    REQUIRE ( CoInitializeEx ( nullptr, COINIT_APARTMENTTHREADED ) == S_OK );
    for ( std::wstring name : { L"AstraZipMenu", L"AstraViewMenu" } )
    {
        auto host =
            LoadLibraryExW ( ( self.parent_path () / ( name + L".exe" ) ).c_str (), nullptr, LOAD_LIBRARY_AS_DATAFILE );
        REQUIRE ( host );
        auto resource = FindResourceW ( host, MAKEINTRESOURCEW ( 1 ), RT_MANIFEST );
        REQUIRE ( resource );
        auto data = LockResource ( LoadResource ( host, resource ) );
        REQUIRE ( data );
        std::string manifest ( static_cast<const char*> ( data ), SizeofResource ( host, resource ) );
        std::string id ( name.begin (), name.end () );
        REQUIRE ( manifest.contains ( "packageName=\"AstraSuite." + id + "\"" ) );
        REQUIRE ( manifest.contains ( "applicationId=\"" + id + "\"" ) );
        FreeLibrary ( host );
    }
    const auto base = fs::current_path ();
    const auto dir  = base / ( L"模拟 安装 " + std::to_wstring ( GetCurrentProcessId () ) );
    REQUIRE ( fs::create_directory ( dir ) );
    fs::copy_file ( self, dir / "AstraZip.exe" );
    fs::copy_file ( self, dir / "AstraView.exe" );
    fs::copy_file ( args[ 1 ], dir / "AstraModern.dll" );
    LocalFree ( args );
    fs::current_path ( dir );
    auto lib = LoadLibraryW ( ( dir / "AstraModern.dll" ).c_str () );
    REQUIRE ( lib );
    auto factory = reinterpret_cast<decltype ( &DllGetClassObject )> ( GetProcAddress ( lib, "DllGetClassObject" ) );
    auto unload  = reinterpret_cast<decltype ( &DllCanUnloadNow )> ( GetProcAddress ( lib, "DllCanUnloadNow" ) );
    REQUIRE ( factory && unload && unload () == S_OK );
    const Paths archives{ dir / L"中文 & 100%.ZIP", dir / L"月 🐱.7z" };
    const Paths pictures{
        dir / L"预 览.png",
        dir / L"另一张.JPG",
        dir / L"1.jxr",
        dir / L"2.wdp",
        dir / L"3.HDP",
        dir / L"4.dds"
    };
    const Paths mixed{ dir / L"目录.zip", pictures[ 0 ], archives[ 1 ] };
    fs::create_directory ( mixed[ 0 ] );
    for ( auto& p : archives )
        std::ofstream ( p ).close ();
    for ( auto& p : pictures )
        std::ofstream ( p ).close ();
    for ( int i : { 1, 2 } )
    {
        CLSID cls{};
        REQUIRE (
            CLSIDFromString (
                i == 1 ? L"{830ae299-4fad-45e0-8fdb-a503daca9901}" : L"{830ae299-4fad-45e0-8fdb-a503daca9902}",
                &cls
            )
            == S_OK
        );
        IClassFactory* maker = nullptr;
        REQUIRE ( factory ( cls, IID_PPV_ARGS ( &maker ) ) == S_OK );
        IExplorerCommand* cmd = nullptr;
        REQUIRE ( maker->CreateInstance ( nullptr, IID_PPV_ARGS ( &cmd ) ) == S_OK );
        maker->Release ();
        REQUIRE ( unload () == S_FALSE );
        PWSTR text = nullptr;
        REQUIRE ( cmd->GetTitle ( nullptr, &text ) == S_OK && *text );
        CoTaskMemFree ( text );
        REQUIRE ( cmd->GetIcon ( nullptr, &text ) == S_OK && wcsstr ( text, L".exe" ) );
        CoTaskMemFree ( text );
        if ( i == 1 )
        {
            IEnumExplorerCommand* list = nullptr;
            REQUIRE ( cmd->EnumSubCommands ( &list ) == S_OK );
            IExplorerCommand* child = nullptr;
            for (
                std::wstring opt :
                { L"--browse", L"--smart", L"--here", L"--named", L"--check", L"--pack", L"--quick-zip", L"--quick-7z" }
            )
            {
                REQUIRE ( list->Next ( 1, &child, nullptr ) == S_OK );
                const bool pack    = opt == L"--pack" || opt.starts_with ( L"--quick" );
                const bool preview = opt == L"--browse";
                REQUIRE ( invoke ( child, pack ? mixed : preview ? Paths{ archives.front () } : archives, opt ) );
                auto        invalid = items ( preview ? archives : mixed );
                EXPCMDSTATE state{};
                REQUIRE ( invalid && child->GetState ( invalid, TRUE, &state ) == S_OK );
                REQUIRE ( state == ( pack ? ECS_ENABLED : ECS_HIDDEN ) );
                invalid->Release ();
                child->Release ();
            }
            REQUIRE ( list->Next ( 1, &child, nullptr ) == S_FALSE );
            list->Release ();
        }
        else
        {
            REQUIRE ( invoke ( cmd, pictures, L"", true ) );
            REQUIRE ( invoke ( cmd, { mixed[ 0 ], pictures[ 0 ] }, L"", true ) );
        }
        cmd->Release ();
        REQUIRE ( unload () == S_OK );
    }
    FreeLibrary ( lib );
    CoUninitialize ();
    fs::current_path ( base );
    for ( int i = 0; i < 100; ++i )
    {
        std::error_code ec;
        fs::remove_all ( dir, ec );
        if ( !ec )
            break;
        Sleep ( 10 );
    }
    REQUIRE ( !fs::exists ( dir ) );
    std::cout << "Two native COM classes, 10 real launches to isolated argv capture passed.\n";
}
