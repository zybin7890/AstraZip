#ifndef ASTRAZIP_INDEX_H
#define ASTRAZIP_INDEX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

    enum az_metadata
    {
        AZ_META_ZIP64        = 1,
        AZ_META_NTFS         = 2,
        AZ_META_UNIX_TIME    = 4,
        AZ_META_UNICODE_PATH = 8,
        AZ_META_UTF8         = 16
    };

    typedef struct
    {
        uint64_t begin, end, count, eocd;
    } az_directory;

    typedef struct
    {
        uint64_t       start, offset, end, size, packed, next;
        uint32_t       crc, attributes;
        uint16_t       method, flags, date, time;
        uint8_t        host, metadata;
        const uint8_t *name, *comment;
        size_t         name_len, comment_len;
        int64_t        mtime_ms;
    } az_record;

    enum az_result
    {
        AZ_UNSUPPORTED,
        AZ_OK,
        AZ_INVALID
    };

    enum az_result az_directory_read ( const uint8_t* data, size_t length, az_directory* dir );
    /* Central metadata only. Do not use these fields for extraction. */
    enum az_result az_central_read ( const uint8_t* data, const az_directory* dir, uint64_t pos, az_record* record );
    enum az_result az_record_read ( const uint8_t* data, const az_directory* dir, uint64_t pos, az_record* record );

#ifdef __cplusplus
}
#endif
#endif
