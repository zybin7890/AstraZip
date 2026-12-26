#include "provider.h"

#include <fstream>
#include <iostream>
#include <shlwapi.h>
#include <string>

#define CHECK( x )                                                                                                     \
    do                                                                                                                 \
    {                                                                                                                  \
        if ( !( x ) )                                                                                                  \
        {                                                                                                              \
            std::cerr << "line " << __LINE__ << ": " #x "\n";                                                          \
            return 1;                                                                                                  \
        }                                                                                                              \
    }                                                                                                                  \
    while ( 0 )
enum Result
{
    Alpha,
    Photo,
    None
};
int main ()
{
    CHECK ( CoInitializeEx ( nullptr, COINIT_APARTMENTTHREADED ) == S_OK );
    auto dll = LoadLibraryExW (
        L"AstraZipThumbnail.dll",
        nullptr,
        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32
    );
    CHECK ( dll );
    auto factory = reinterpret_cast<decltype ( &DllGetClassObject )> ( GetProcAddress ( dll, "DllGetClassObject" ) );
    auto unload  = reinterpret_cast<decltype ( &DllCanUnloadNow )> ( GetProcAddress ( dll, "DllCanUnloadNow" ) );
    CHECK ( factory && unload && unload () == S_OK );
    struct Case
    {
        std::string file;
        Result      expected;
    };
    const Case cases[] = {
        { "alpha.zip", Alpha },
        { "pages.cbz", Photo },
        { "recover.cbz", Alpha },
        { "none.zip", None },
        { "crc.zip", None },
        { "cut.zip", None },
        { "oversize.zip", None },
        { "encrypted.zip", None },
        { "too-large.zip", None }
    };
    for ( auto& [ file, expected ] : cases )
    {
        std::cout << file << " ";
        std::ifstream f ( file, std::ios::binary );
        CHECK ( f );
        std::string bytes ( ( std::istreambuf_iterator<char> ( f ) ), {} );
        auto input = SHCreateMemStream ( reinterpret_cast<const BYTE*> ( bytes.data () ), UINT ( bytes.size () ) );
        CHECK ( input );
        IClassFactory* maker{};
        CHECK ( factory ( file.ends_with ( ".zip" ) ? zipId : cbzId, IID_PPV_ARGS ( &maker ) ) == S_OK );
        IInitializeWithStream* init{};
        CHECK ( maker->CreateInstance ( nullptr, IID_PPV_ARGS ( &init ) ) == S_OK );
        maker->Release ();
        IThumbnailProvider* handler{};
        CHECK ( init->QueryInterface ( IID_PPV_ARGS ( &handler ) ) == S_OK );
        HBITMAP       bmp{};
        WTS_ALPHATYPE alpha{};
        CHECK ( FAILED ( handler->GetThumbnail ( 4, &bmp, &alpha ) ) );
        CHECK ( init->Initialize ( input, STGM_READ ) == S_OK );
        CHECK ( FAILED ( init->Initialize ( input, STGM_READ ) ) );
        input->Release ();
        init->Release ();
        CHECK ( unload () == S_FALSE );
        CHECK ( handler->GetThumbnail ( 0, &bmp, &alpha ) == E_INVALIDARG );
        HRESULT hr = handler->GetThumbnail ( 4, &bmp, &alpha );
        if ( expected == None )
        {
            CHECK ( hr == WTS_E_FAILEDEXTRACTION && !bmp && alpha == WTSAT_UNKNOWN );
            std::cout << "fallback\n";
        }
        else
        {
            CHECK ( hr == S_OK && bmp && alpha == WTSAT_ARGB );
            DIBSECTION dib{};
            CHECK ( GetObjectW ( bmp, sizeof ( dib ), &dib ) == sizeof ( dib ) );
            CHECK ( dib.dsBm.bmHeight == 2 && dib.dsBm.bmBitsPixel == 32 );
            auto pixels = static_cast<const BYTE*> ( dib.dsBm.bmBits );
            std::cout << dib.dsBm.bmWidth << "x2 PBGRA ";
            for ( int i = 0; i < 4; ++i )
                std::cout << int ( pixels[ i ] ) << ' ';
            std::cout << '\n';
            if ( expected == Alpha )
            {
                CHECK ( dib.dsBm.bmWidth == 2 );
                const BYTE pattern[]{ 0, 0, 128, 128, 0, 0, 0, 0, 255, 0, 0, 255, 255, 255, 255, 255 };
                CHECK ( !memcmp ( pixels, pattern, sizeof ( pattern ) ) );
            }
            else
            {
                CHECK ( dib.dsBm.bmWidth == 4 );
                CHECK (
                    abs ( pixels[ 0 ] - 220 ) <= 3 && abs ( pixels[ 1 ] - 100 ) <= 3 && abs ( pixels[ 2 ] - 20 ) <= 3
                    && pixels[ 3 ] == 255
                );
            }
            DeleteObject ( bmp );
            CHECK ( handler->GetThumbnail ( 1, &bmp, &alpha ) == S_OK );
            CHECK ( GetObjectW ( bmp, sizeof ( dib ), &dib ) == sizeof ( dib ) );
            CHECK ( dib.dsBm.bmWidth == 1 && dib.dsBm.bmHeight == 1 );
            DeleteObject ( bmp );
        }
        handler->Release ();
        CHECK ( unload () == S_OK );
    }
    FreeLibrary ( dll );
    CoUninitialize ();
}
