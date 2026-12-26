#include "test_store.h"

#define CHECK( x )                                                                                                     \
    do                                                                                                                 \
    {                                                                                                                  \
        if ( !( x ) )                                                                                                  \
        {                                                                                                              \
            std::cerr << "line " << __LINE__ << ": " #x "\n";                                                          \
            return 1;                                                                                                  \
        }                                                                                                              \
    }                                                                                                                  \
    while ( false )
int main ()
{
    const Text dll  = L"E:\\测试 目录\\AstraZipThumbnail.dll";
    const Text link = Text ( L".zip\\ShellEx\\" ) + thumbnail;
    Memory     data;
    auto       zip = [ & ] ( bool on )
    {
        return change ( data, on, L".zip", L"{Z}", dll );
    };
    CHECK ( zip ( false ) == ok && data.keys.empty () );
    data.inherited = true;
    CHECK ( zip ( true ) == conflict && data.keys.empty () );
    data.inherited           = false;
    data.keys[ link ][ L"" ] = L"Other";
    CHECK ( zip ( true ) == conflict && zip ( false ) == ok && data.keys[ link ][ L"" ] == L"Other" );
    data.keys.clear ();
    for ( Text failedKey : { Text ( L"CLSID\\{Z}" ), Text ( L"CLSID\\{Z}\\InprocServer32" ), link } )
    {
        data.blocked = failedKey;
        CHECK ( zip ( true ) == failed && data.keys.empty () );
    }
    data.blocked.clear ();
    CHECK ( zip ( true ) == ok && zip ( true ) == ok && data.keys.size () == 3 );
    CHECK ( change ( data, false, L".zip", L"{Z}", L"Other.dll" ) == conflict && data.keys.size () == 3 );
    CHECK ( change ( data, true, L".cbz", L"{C}", dll ) == ok );
    CHECK ( zip ( false ) == ok && data.keys.size () == 3 );
    CHECK ( change ( data, false, L".cbz", L"{C}", dll ) == ok && data.keys.empty () );
    CHECK ( zip ( true ) == ok );
    data.keys[ link ][ L"" ] = L"Replacement";
    CHECK ( zip ( false ) == ok && data.keys.size () == 1 && data.keys[ link ][ L"" ] == L"Replacement" );
    std::cout << "In-memory registration: explicit enable, rollback, conflict and removal passed\n";
}
