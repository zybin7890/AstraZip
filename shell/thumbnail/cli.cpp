#include "integration.h"

#include <iostream>
#include <string_view>

int main ( int argc, char** argv )
{
    using namespace AstraThumbnail;
    if ( argc != 3 || ( std::string_view ( argv[ 1 ] ) != "--enable" && std::string_view ( argv[ 1 ] ) != "--disable" )
         || ( std::string_view ( argv[ 2 ] ) != ".zip" && std::string_view ( argv[ 2 ] ) != ".cbz" ) )
    {
        std::cerr << "AstraZipThumbnailSetup.exe --enable|--disable .zip|.cbz\n";
        return 2;
    }
    auto result = setEnabled (
        std::string_view ( argv[ 2 ] ) == ".zip" ? Format::Zip : Format::Cbz,
        std::string_view ( argv[ 1 ] ) == "--enable"
    );
    if ( result == Result::Ok )
        return 0;
    if ( result == Result::Conflict )
    {
        std::cerr << "Existing handler or different owner\n";
        return 3;
    }
    std::cerr << "Unable to update registry or provider unavailable\n";
    return 1;
}
