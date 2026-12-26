#include "safety.h"

#include <string.h>

/* Apply Windows naming rules on both platforms so a portable archive cannot
   turn into a device path or an alternate stream on the other system. */
static int valid_part ( const char* p, size_t n )
{
    if ( !n || p[ n - 1 ] == ' ' || p[ n - 1 ] == '.' )
        return 0;
    char   stem[ 9 ] = { 0 };
    size_t i         = 0;
    for ( ; i < n && p[ i ] != '.' && p[ i ] != ' '; ++i )
    {
        if ( i == sizeof ( stem ) - 1 )
            return 1;
        stem[ i ] = p[ i ] >= 'a' && p[ i ] <= 'z' ? p[ i ] - ( 'a' - 'A' ) : p[ i ];
    }
    if ( !strcmp ( stem, "CON" ) || !strcmp ( stem, "PRN" ) || !strcmp ( stem, "AUX" ) || !strcmp ( stem, "NUL" )
         || !strcmp ( stem, "CONIN$" ) || !strcmp ( stem, "CONOUT$" ) )
        return 0;
    if ( !memcmp ( stem, "COM", 3 ) || !memcmp ( stem, "LPT", 3 ) )
    {
        if ( i == 4 && stem[ 3 ] >= '0' && stem[ 3 ] <= '9' )
            return 0;
        if ( i == 5 && (unsigned char) stem[ 3 ] == 0xc2
             && ( (unsigned char) stem[ 4 ] == 0xb9 || (unsigned char) stem[ 4 ] == 0xb2
                  || (unsigned char) stem[ 4 ] == 0xb3 ) )
            return 0;
    }
    return 1;
}

int az_relative_name ( const char* name, size_t length )
{
    size_t start = 0;
    for ( size_t i = 0; i < length; ++i )
    {
        unsigned char c = (unsigned char) name[ i ];
        if ( c < 32 || strchr ( "\\:*?\"<>|", c ) )
            return 0;
        if ( c == '/' )
        {
            if ( !valid_part ( name + start, i - start ) )
                return 0;
            start = i + 1;
        }
    }
    return valid_part ( name + start, length - start );
}
