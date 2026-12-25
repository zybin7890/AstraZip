#ifndef ASTRAZIP_INDEX_H
#define ASTRAZIP_INDEX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t begin, end, count;
} az_directory;

typedef struct {
    uint32_t start, offset, end, size, packed, crc, attributes, next;
    uint16_t method, flags, date, time;
    const uint8_t *name, *comment;
    size_t name_len, comment_len;
    int64_t mtime_ms;
} az_record;

enum az_result { AZ_UNSUPPORTED, AZ_OK, AZ_INVALID };

enum az_result az_directory_read(const uint8_t *data, size_t length, az_directory *dir);
enum az_result az_record_read(const uint8_t *data, const az_directory *dir, uint32_t pos,
                              az_record *record);

#ifdef __cplusplus
}
#endif
#endif
