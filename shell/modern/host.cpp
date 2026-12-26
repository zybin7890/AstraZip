// Identity-bearing launcher, separate from the existing unpackaged application.
#include <cwchar>
#include <windows.h>

int WINAPI WinMain ( HINSTANCE, HINSTANCE, LPSTR, int )
{
    wchar_t path[ 32768 ];
    DWORD   n = GetModuleFileNameW ( nullptr, path, 32768 );
    if ( !n || n >= 32768 )
        return 1;
    auto name = wcsrchr ( path, L'\\' );
    if ( !name || wcscpy_s ( name + 1, 32768 - ( name + 1 - path ), ASTRA_APP ) )
        return 1;
    STARTUPINFOW        si{ sizeof ( si ) };
    PROCESS_INFORMATION pi{};
    if ( !CreateProcessW ( path, nullptr, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi ) )
        return 1;
    CloseHandle ( pi.hThread );
    CloseHandle ( pi.hProcess );
    return 0;
}
