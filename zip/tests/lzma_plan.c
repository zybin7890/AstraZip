/* Regression test for the per-call LZMA2 block plan. No files or timing. */
#include "Alloc.h"
#include "Lzma2Dec.h"
#include "Lzma2Enc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "lzma_plan.c:%d: %s\n", __LINE__, #expr); exit(EXIT_FAILURE); \
} } while (0)

enum { BLOCK = 65536, TOTAL = 3 * BLOCK + 113 };
enum Mode { MEMORY, STREAM, READ_ERROR, WRITE_ERROR };
static Byte src[TOTAL + 1], packed[TOTAL + 4096], decoded[TOTAL], legacy[sizeof(packed)];
static size_t used;
static CLzma2EncHandle enc;

typedef struct { ISeqInStream vt; size_t pos, size; int fail; } Reader;
typedef struct { ISeqOutStream vt; size_t pos; int fail; } Writer;

static SRes read_part(ISeqInStreamPtr stream, void *buf, size_t *size)
{
    Reader *r = (Reader *)stream;
    size_t n = r->size - r->pos;
    if (r->fail && r->pos) { *size = 0; return SZ_ERROR_READ; }
    if (n > *size) n = *size;
    if (n > 997) n = 997; /* legal short reads inside a block */
    memcpy(buf, src + r->pos, n);
    r->pos += n;
    *size = n;
    return SZ_OK;
}

static size_t write_part(ISeqOutStreamPtr stream, const void *buf, size_t size)
{
    Writer *w = (Writer *)stream;
    if (w->fail || size > sizeof(packed) - w->pos) return 0;
    memcpy(packed + w->pos, buf, size);
    w->pos += size;
    return size;
}

static SRes cancel_after_work(ICompressProgressPtr p, UInt64 input, UInt64 output)
{
    (void)p;
    (void)output;
    return input ? SZ_ERROR_PROGRESS : SZ_OK;
}

static SRes encode(enum Mode mode, size_t size, const size_t *plan, size_t count,
                   ICompressProgressPtr progress)
{
    Reader r = { { read_part }, 0, size, mode == READ_ERROR };
    Writer w = { { write_part }, 0, mode == WRITE_ERROR };
    SRes rc;
    used = sizeof(packed);
    if (mode == MEMORY)
        return Lzma2Enc_Encode2Plan(enc, NULL, packed, &used, NULL, src, size,
                                   progress, plan, count);
    rc = Lzma2Enc_Encode2Plan(enc, &w.vt, NULL, NULL, &r.vt, NULL, 0,
                              progress, plan, count);
    used = w.pos;
    return rc;
}

/* A round trip alone would also pass if an encoder ignored the plan. */
static void verify(const size_t *plan, size_t count)
{
    CLzma2Dec parser = { 0 };
    ELzmaStatus status;
    SizeT n = used, out = TOTAL;
    size_t pos = 0, end = 0, index = 0;
    CHECK(Lzma2Decode(decoded, &out, packed, &n, Lzma2Enc_WriteProperties(enc),
                      LZMA_FINISH_END, &status, &g_Alloc) == SZ_OK);
    CHECK(status == LZMA_STATUS_FINISHED_WITH_MARK && n == used && out == TOTAL);
    CHECK(memcmp(decoded, src, TOTAL) == 0);
    Lzma2Dec_Init(&parser);
    while (pos < used) {
        int state;
        n = used - pos;
        state = Lzma2Dec_Parse(&parser, TOTAL - parser.decoder.dicPos, packed + pos, &n, 1);
        CHECK(n && n <= used - pos && parser.decoder.dicPos <= TOTAL);
        pos += n;
        if (state == LZMA2_PARSE_STATUS_NEW_BLOCK) {
            CHECK(index < count && parser.decoder.dicPos == end);
            end += plan[index++];
        } else if (state == LZMA_STATUS_FINISHED_WITH_MARK) {
            CHECK(pos == used && end == TOTAL && index == count && parser.decoder.dicPos == end);
            return;
        } else CHECK(state == LZMA2_PARSE_STATUS_NEW_CHUNK);
    }
    CHECK(0 && "missing LZMA2 end marker");
}

int main(void)
{
    const size_t full[] = { 17, BLOCK - 17, 113, BLOCK, BLOCK };
    const size_t tail[] = { BLOCK / 2, BLOCK, BLOCK / 2, BLOCK, 113 };
    const size_t fixed[] = { BLOCK, BLOCK, BLOCK, 113 };
    const size_t zero[] = { BLOCK, 0, BLOCK, BLOCK, 113 };
    const size_t over[] = { BLOCK + 1, BLOCK - 1, BLOCK, 113 };
    ICompressProgress cancel = { cancel_after_work };
    CLzma2EncProps props;
    size_t legacy_size = sizeof(legacy);
    UInt32 seed = 4739;
    for (size_t i = 0; i < sizeof(src); ++i) {
        seed = seed * 1664525u + 1013904223u;
        src[i] = i < BLOCK ? (Byte)(i % 31) : (Byte)(seed >> 24);
    }
    enc = Lzma2Enc_Create(&g_Alloc, &g_Alloc);
    CHECK(enc);
    Lzma2EncProps_Init(&props);
    props.blockSize = BLOCK;
    props.lzmaProps.dictSize = BLOCK / 2;
    props.lzmaProps.numThreads = 1;
    props.lzmaProps.reduceSize = TOTAL;
    props.numBlockThreads_Max = props.numTotalThreads = 2;
    CHECK(Lzma2Enc_SetProps(enc, &props) == SZ_OK);
    Lzma2Enc_SetDataSize(enc, TOTAL);

    CHECK(encode(STREAM, TOTAL, full, COUNT(full), NULL) == SZ_OK);
    verify(full, COUNT(full));
    CHECK(encode(MEMORY, TOTAL, tail, COUNT(tail), NULL) == SZ_OK);
    verify(tail, COUNT(tail));
    CHECK(encode(STREAM, TOTAL, NULL, 1, NULL) == SZ_ERROR_PARAM);
    CHECK(encode(STREAM, TOTAL, zero, COUNT(zero), NULL) == SZ_ERROR_PARAM);
    CHECK(encode(MEMORY, TOTAL, over, COUNT(over), NULL) == SZ_ERROR_PARAM);
    CHECK(encode(STREAM, TOTAL, full, COUNT(full) - 1, NULL) == SZ_ERROR_PARAM);
    CHECK(encode(MEMORY, TOTAL - 1, full, COUNT(full), NULL) == SZ_ERROR_PARAM);
    CHECK(encode(STREAM, TOTAL - 1, full, COUNT(full), NULL) == SZ_ERROR_INPUT_EOF);
    CHECK(encode(STREAM, TOTAL + 1, tail, COUNT(tail), NULL) == SZ_ERROR_DATA);
    CHECK(encode(READ_ERROR, TOTAL, tail, COUNT(tail), NULL) == SZ_ERROR_READ);
    CHECK(encode(WRITE_ERROR, TOTAL, full, COUNT(full), NULL) == SZ_ERROR_WRITE);
    CHECK(encode(STREAM, TOTAL, tail, COUNT(tail), &cancel) == SZ_ERROR_PROGRESS);
    CHECK(encode(STREAM, TOTAL, tail, COUNT(tail), NULL) == SZ_OK);
    verify(tail, COUNT(tail));

    CHECK(encode(MEMORY, TOTAL, NULL, 0, NULL) == SZ_OK);
    verify(fixed, COUNT(fixed));
    CHECK(Lzma2Enc_Encode2(enc, NULL, legacy, &legacy_size, NULL, src, TOTAL, NULL) == SZ_OK);
    CHECK(legacy_size == used && memcmp(legacy, packed, used) == 0);
    props.numBlockThreads_Max = props.numTotalThreads = 1;
    CHECK(Lzma2Enc_SetProps(enc, &props) == SZ_OK);
    CHECK(encode(MEMORY, TOTAL, full, COUNT(full), NULL) == SZ_OK);
    verify(full, COUNT(full));
    Lzma2Enc_Destroy(enc);
    puts("LZMA2 block plan: OK");
    return 0;
}
