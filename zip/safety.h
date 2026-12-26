#ifndef ASTRAZIP_SAFETY_H
#define ASTRAZIP_SAFETY_H
#include <stddef.h>

#ifdef __cplusplus
extern "C"
{
#endif
    /* Cross-platform member names, UTF-8, slash separators, no trailing slash. */
    int az_relative_name ( const char* name, size_t length );
#ifdef __cplusplus
}
#endif
#endif
