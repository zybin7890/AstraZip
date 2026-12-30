#include "zip_index.h"

#include <libdeflate.h>
#include <stdbool.h>
#include <string.h>

/* Single-disk ZIP32 and ZIP64, stored/deflate. Never combine an external
   decoder's path metadata with file offsets obtained here. */
static uint16_t le16 ( const uint8_t* p )
{
    return (uint16_t) ( p[ 0 ] | ( (uint16_t) p[ 1 ] << 8 ) );
}
static uint32_t le32 ( const uint8_t* p )
{
    return (uint32_t) le16 ( p ) | ( (uint32_t) le16 ( p + 2 ) << 16 );
}
static uint64_t le64 ( const uint8_t* p )
{
    return le32 ( p ) | ( (uint64_t) le32 ( p + 4 ) << 32 );
}

static enum az_result directory ( const uint8_t* data, size_t at, az_directory* dir )
{
    const uint8_t* p    = data + at;
    const uint16_t here = le16 ( p + 8 ), count = le16 ( p + 10 );
    const uint32_t span = le32 ( p + 12 ), begin = le32 ( p + 16 );
    dir->eocd = at;
    /* Exactly 65535 members is also a valid classic archive. Check the
       ordinary layout first so a locator-like comment cannot shadow it. */
    if ( !le32 ( p + 4 ) && here == count && (uint64_t) begin + span == at )
    {
        dir->begin = begin;
        dir->end   = at;
        dir->count = count;
    }
    else
    {
        if ( at < 20 || le32 ( p - 20 ) != 0x07064b50 )
            return AZ_UNSUPPORTED;
        const uint8_t* loc = p - 20;
        if ( le32 ( loc + 4 ) || le32 ( loc + 16 ) != 1 || ( le16 ( p + 4 ) && le16 ( p + 4 ) != UINT16_MAX )
             || ( le16 ( p + 6 ) && le16 ( p + 6 ) != UINT16_MAX ) )
            return AZ_UNSUPPORTED;
        const uint64_t offset = le64 ( loc + 8 );
        if ( offset > at - 20 || at - 20 - offset < 56 )
            return AZ_INVALID;
        const uint8_t* z = data + offset;
        if ( le32 ( z ) != 0x06064b50 || le64 ( z + 4 ) != at - 20 - offset - 12 )
            return AZ_INVALID;
        /* Version 2 encrypted directories and extensible records need the codec. */
        if ( le64 ( z + 4 ) != 44 || le16 ( z + 14 ) >= 62 || le32 ( z + 16 ) || le32 ( z + 20 ) )
            return AZ_UNSUPPORTED;
        dir->count = le64 ( z + 32 );
        dir->begin = le64 ( z + 48 );
        dir->end   = offset;
        if ( le64 ( z + 24 ) != dir->count || dir->begin > offset || le64 ( z + 40 ) != offset - dir->begin
             || ( here != UINT16_MAX && here != dir->count ) || ( count != UINT16_MAX && count != dir->count )
             || ( span != UINT32_MAX && span != le64 ( z + 40 ) ) || ( begin != UINT32_MAX && begin != dir->begin ) )
            return AZ_INVALID;
    }
    if ( dir->count > ( dir->end - dir->begin ) / 46 )
        return AZ_INVALID;
    return AZ_OK;
}

enum az_result az_directory_read ( const uint8_t* data, size_t length, az_directory* dir )
{
    if ( length < 22 || length > PTRDIFF_MAX )
        return AZ_UNSUPPORTED;
    if ( le32 ( data ) != 0x04034b50 && le32 ( data ) != 0x06054b50 && le32 ( data ) != 0x06064b50 )
        return AZ_UNSUPPORTED;
    const size_t stop = length > 65557 ? length - 65557 : 0;
    for ( size_t i = length - 22;; --i )
    {
        const uint8_t* p = data + i;
        if ( le32 ( p ) == 0x06054b50 && le16 ( p + 20 ) == length - i - 22 )
            return directory ( data, i, dir );
        if ( i == stop )
            break;
    }
    return AZ_UNSUPPORTED;
}

static enum az_result extras ( const uint8_t* p, size_t n, az_record* r, uint16_t disk, bool local )
{
    /* APPNOTE 4.5.3: present values are ordered by the sentinel fields,
       not by a fixed array index. Local headers carry both sizes. */
    const bool   size64 = r->size == UINT32_MAX, packed64 = r->packed == UINT32_MAX;
    const bool   offset64 = !local && r->start == UINT32_MAX, disk64 = disk == UINT16_MAX;
    const size_t required = 8u * (size_t) ( size64 + packed64 + offset64 ) + 4u * disk64;
    bool         found    = false;
    if ( disk && !disk64 )
        return AZ_UNSUPPORTED;
    if ( local && size64 != packed64 )
        return AZ_INVALID;
    while ( n >= 4 )
    {
        const uint16_t type = le16 ( p );
        const size_t   s    = le16 ( p + 2 );
        if ( s > n - 4 )
            return AZ_INVALID;
        p += 4;
        if ( type == 0x9901 )
            return AZ_UNSUPPORTED; /* AES */
        if ( type == 1 )
        {
            r->metadata |= AZ_META_ZIP64;
            if ( found || s < required )
                return AZ_INVALID;
            if ( !required || s != required )
                return AZ_UNSUPPORTED;
            found                = true;
            const uint8_t* value = p;
            if ( size64 )
            {
                r->size = le64 ( value );
                value += 8;
            }
            if ( packed64 )
            {
                r->packed = le64 ( value );
                value += 8;
            }
            if ( offset64 )
            {
                r->start = le64 ( value );
                value += 8;
            }
            if ( disk64 && le32 ( value ) )
                return AZ_UNSUPPORTED;
        }
        if ( !local && type == 0x7075 && s > 5 && p[ 0 ] == 1
             && le32 ( p + 1 ) == libdeflate_crc32 ( 0, r->name, r->name_len ) )
        {
            r->name     = p + 5;
            r->name_len = s - 5;
            r->metadata |= AZ_META_UNICODE_PATH;
            r->flags |= 0x800;
        }
        if ( !local && type == 0x5455 && s >= 5 && ( p[ 0 ] & 1 ) )
        {
            r->metadata |= AZ_META_UNIX_TIME;
            r->mtime_ms = (int64_t) (int32_t) le32 ( p + 1 ) * 1000;
        }
        if ( !local && type == 10 && s >= 32 && le16 ( p + 4 ) == 1 && le16 ( p + 6 ) == 24 )
        {
            const uint64_t t = le64 ( p + 8 );
            r->metadata |= AZ_META_NTFS;
            if ( t != 0 )
                r->mtime_ms = (int64_t) ( t / 10000 ) - 11644473600000LL;
        }
        p += s;
        n -= s + 4;
    }
    return n || ( required && !found ) ? AZ_INVALID : AZ_OK;
}

static bool descriptor ( const uint8_t* p, bool wide, const az_record* r )
{
    return le32 ( p ) == r->crc
        && ( wide ? le64 ( p + 4 ) == r->packed && le64 ( p + 12 ) == r->size
                  : le32 ( p + 4 ) == r->packed && le32 ( p + 8 ) == r->size );
}

enum az_result az_central_read ( const uint8_t* data, const az_directory* dir, uint64_t pos, az_record* r )
{
    if ( pos < dir->begin || pos > dir->end || dir->end - pos < 46 )
        return AZ_INVALID;
    const uint8_t* p = data + pos;
    if ( le32 ( p ) != 0x02014b50 )
        return AZ_INVALID;
    r->host                  = p[ 5 ];
    r->flags                 = le16 ( p + 8 );
    r->method                = le16 ( p + 10 );
    r->time                  = le16 ( p + 12 );
    r->date                  = le16 ( p + 14 );
    r->crc                   = le32 ( p + 16 );
    r->packed                = le32 ( p + 20 );
    r->size                  = le32 ( p + 24 );
    r->name_len              = le16 ( p + 28 );
    const size_t extra_len   = le16 ( p + 30 );
    r->comment_len           = le16 ( p + 32 );
    r->attributes            = le32 ( p + 38 );
    r->start                 = le32 ( p + 42 );
    r->mtime_ms              = 0;
    r->metadata              = ( r->flags & 0x800 ) ? AZ_META_UTF8 : 0;
    const size_t record_size = 46 + r->name_len + extra_len + r->comment_len;
    if ( !r->name_len || record_size > dir->end - pos )
        return AZ_INVALID;
    r->name    = p + 46;
    r->comment = r->name + r->name_len + extra_len;
    r->next    = pos + record_size;
    return AZ_OK;
}

enum az_result az_record_read ( const uint8_t* data, const az_directory* dir, uint64_t pos, az_record* r )
{
    if ( az_central_read ( data, dir, pos, r ) != AZ_OK )
        return AZ_INVALID;
    if ( ( r->flags & ~0x080e ) || ( r->method != 0 && r->method != 8 ) )
        return AZ_UNSUPPORTED;
    const uint8_t* p         = data + pos;
    const size_t   extra_len = le16 ( p + 30 );
    const size_t   raw_len   = r->name_len;
    const bool     wide      = r->size == UINT32_MAX || r->packed == UINT32_MAX;
    enum az_result state     = extras ( r->name + raw_len, extra_len, r, le16 ( p + 34 ), false );
    if ( state != AZ_OK )
        return state;
    if ( r->size > INT64_MAX || ( !r->method && r->packed != r->size ) )
        return AZ_INVALID;

    /* Compare the original local and central names before using the central
       Unicode path. Only form a pointer after checking its full byte range. */
    if ( r->start > dir->begin || dir->begin - r->start < 30 )
        return AZ_INVALID;
    const uint8_t* local = data + r->start;
    if ( le32 ( local ) != 0x04034b50 || le16 ( local + 6 ) != le16 ( p + 8 ) || le16 ( local + 8 ) != r->method
         || le16 ( local + 26 ) != raw_len )
        return AZ_INVALID;
    const size_t local_extra = le16 ( local + 28 ), header = 30 + raw_len + local_extra;
    if ( header > dir->begin - r->start || memcmp ( local + 30, p + 46, raw_len ) )
        return AZ_INVALID;
    r->offset = r->start + header;
    if ( r->packed > dir->begin - r->offset )
        return AZ_INVALID;
    r->end = r->offset + r->packed;

    az_record  sizes      = { .size = le32 ( local + 22 ), .packed = le32 ( local + 18 ) };
    const bool local_wide = sizes.size == UINT32_MAX || sizes.packed == UINT32_MAX;
    state                 = extras ( local + 30 + raw_len, local_extra, &sizes, 0, true );
    if ( state != AZ_OK )
        return state;
    const bool     stream = ( r->flags & 8 ) != 0;
    const uint32_t crc    = le32 ( local + 14 );
    if ( ( ( !stream || crc ) && crc != r->crc ) || ( ( !stream || sizes.size ) && sizes.size != r->size )
         || ( ( !stream || sizes.packed ) && sizes.packed != r->packed ) )
        return AZ_INVALID;
    if ( stream )
    {
        const bool     zip64 = wide || local_wide;
        const size_t   n     = zip64 ? 20 : 12;
        const uint64_t left  = dir->begin - r->end;
        const uint8_t* d     = data + r->end;
        if ( left < n )
            return AZ_INVALID;
        /* The optional signature can itself be the CRC. Match the complete
           descriptor and include it in the subsequent overlap check. */
        if ( left >= n + 4 && le32 ( d ) == 0x08074b50 && descriptor ( d + 4, zip64, r ) )
            r->end += 4;
        else if ( !descriptor ( d, zip64, r ) )
            return AZ_INVALID;
        r->end += n;
    }
    return AZ_OK;
}
