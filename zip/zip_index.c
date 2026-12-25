#include "zip_index.h"
#include <libdeflate.h>
#include <string.h>

/* This reader deliberately accepts only single-disk ZIP32 stored/deflate.
   Never blend an external decoder's path metadata with these file offsets. */
static uint16_t le16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static uint32_t le32(const uint8_t *p) {
    return (uint32_t)le16(p) | ((uint32_t)le16(p + 2) << 16);
}

enum az_result az_directory_read(const uint8_t *data, size_t length, az_directory *dir) {
    if (length < 22 || length > UINT32_MAX) return AZ_UNSUPPORTED;
    if (le32(data) != 0x04034b50 && le32(data) != 0x06054b50) return AZ_UNSUPPORTED;
    const size_t stop = length > 65557 ? length - 65557 : 0;
    for (size_t i = length - 22;; --i) {
        const uint8_t *p = data + i;
        if (le32(p) == 0x06054b50 && le16(p + 20) == length - i - 22) {
            if (le32(p + 4) || le16(p + 8) != le16(p + 10) ||
                le16(p + 10) == UINT16_MAX || le32(p + 12) == UINT32_MAX ||
                le32(p + 16) == UINT32_MAX) return AZ_UNSUPPORTED;
            if ((uint64_t)le32(p + 16) + le32(p + 12) != i) return AZ_UNSUPPORTED;
            dir->count = le16(p + 10);
            dir->begin = le32(p + 16);
            dir->end = (uint32_t)i;
            if (dir->count * 46u > le32(p + 12)) return AZ_INVALID;
            return AZ_OK;
        }
        if (i == stop) break;
    }
    return AZ_UNSUPPORTED;
}

static enum az_result extras(const uint8_t *p, size_t n, az_record *r) {
    while (n >= 4) {
        const uint16_t type = le16(p);
        const size_t s = le16(p + 2);
        if (s > n - 4) return AZ_INVALID;
        p += 4;
        if (type == 1 || type == 0x9901) return AZ_UNSUPPORTED; /* ZIP64, AES */
        if (type == 0x7075 && s > 5 && p[0] == 1 &&
            le32(p + 1) == libdeflate_crc32(0, r->name, r->name_len)) {
            r->name = p + 5;
            r->name_len = s - 5;
            r->flags |= 0x800;
        }
        if (type == 0x5455 && s >= 5 && (p[0] & 1))
            r->mtime_ms = (int64_t)(int32_t)le32(p + 1) * 1000;
        if (type == 10 && s >= 32 && le16(p + 4) == 1 && le16(p + 6) == 24) {
            const uint64_t t = le32(p + 8) | ((uint64_t)le32(p + 12) << 32);
            if (t != 0) r->mtime_ms = (int64_t)(t / 10000) - 11644473600000LL;
        }
        p += s;
        n -= s + 4;
    }
    return n ? AZ_INVALID : AZ_OK;
}

enum az_result az_record_read(const uint8_t *data, const az_directory *dir, uint32_t pos,
                              az_record *r) {
    if (pos < dir->begin || pos > dir->end || dir->end - pos < 46) return AZ_INVALID;
    const uint8_t *p = data + pos;
    if (le32(p) != 0x02014b50) return AZ_INVALID;
    r->flags = le16(p + 8);
    r->method = le16(p + 10);
    r->time = le16(p + 12);
    r->date = le16(p + 14);
    r->crc = le32(p + 16);
    r->packed = le32(p + 20);
    r->size = le32(p + 24);
    r->name_len = le16(p + 28);
    const size_t extra_len = le16(p + 30);
    r->comment_len = le16(p + 32);
    r->attributes = le32(p + 38);
    r->start = le32(p + 42);
    r->mtime_ms = 0;
    if (le16(p + 34) || (r->flags & ~0x080e) || (r->method != 0 && r->method != 8) ||
        r->size == UINT32_MAX || r->packed == UINT32_MAX || r->start == UINT32_MAX)
        return AZ_UNSUPPORTED;
    if (r->method == 0 && r->packed != r->size) return AZ_INVALID;
    const size_t record_size = 46 + r->name_len + extra_len + r->comment_len;
    if (!r->name_len || record_size > dir->end - pos) return AZ_INVALID;
    r->name = p + 46;
    r->comment = r->name + r->name_len + extra_len;
    r->next = pos + (uint32_t)record_size;

    /* Check local names, flags, method, data boundaries and optional descriptor.
       A separate sorted interval pass rejects overlapping local records. */
    if (r->start > dir->begin || dir->begin - r->start < 30) return AZ_INVALID;
    const uint8_t *local = data + r->start;
    if (le32(local) != 0x04034b50 || le16(local + 6) != r->flags ||
        le16(local + 8) != r->method || le16(local + 26) != r->name_len) return AZ_INVALID;
    const uint64_t body = (uint64_t)r->start + 30 + r->name_len + le16(local + 28);
    if (body + r->packed > dir->begin || memcmp(local + 30, r->name, r->name_len))
        return AZ_INVALID;
    r->offset = (uint32_t)body;
    r->end = r->offset + r->packed;
    const uint8_t *sizes = local + 14;
    if (r->flags & 8) {
        if (dir->begin - r->end < 12) return AZ_INVALID;
        if (le32(data + r->end) == 0x08074b50 && r->crc != 0x08074b50) {
            if (dir->begin - r->end < 16) return AZ_INVALID;
            r->end += 4;
        }
        sizes = data + r->end;
        r->end += 12;
    }
    if (le32(sizes) == UINT32_MAX || le32(sizes + 4) == UINT32_MAX ||
        le32(sizes + 8) == UINT32_MAX) return AZ_UNSUPPORTED;
    if (le32(sizes) != r->crc || le32(sizes + 4) != r->packed || le32(sizes + 8) != r->size)
        return AZ_INVALID;
    return extras(r->name + r->name_len, extra_len, r);
}
