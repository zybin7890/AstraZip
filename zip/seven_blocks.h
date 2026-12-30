#pragma once
#include "archive.h"
namespace az::detail
{
// Called in archive order. Only complete, independently decoded spans reach the consumer.
using SevenWrite = std::function<void ( int, const char*, size_t, bool )>;
// Optional random-access sink for a single staged file. The caller thread
// writes disjoint spans and closes the file through SevenWrite after the CRC.
// A null data pointer accounts for bytes already decoded into a mapped span.
using SevenWriteAt = std::function<void ( qint64, const char*, size_t )>;
// Request a new, sized staging file on the calling thread. Returning null
// keeps the rolling dictionary and explicit writes.
using SevenStage = std::function<QFile*()>;
#ifdef ASTRA_SYSTEM_LZMA2
inline int decodeSevenBlocks (
    const Archive&,
    const Engine&,
    const SevenWrite&   = {},
    const SevenWriteAt& = {},
    const SevenStage&   = {}
)
{
    return 0;
}
#else
int decodeSevenBlocks (
    const Archive&,
    const Engine&,
    const SevenWrite&   = {},
    const SevenWriteAt& = {},
    const SevenStage&   = {}
);
#endif
#ifdef ASTRA_NATIVE_7Z_ENC
// Pure C/ASM in-process standard 7z writer backed by 7-Zip LZMA SDK Lzma2Enc.
// Returns false (leaving part untouched) when the job needs password, split
// volumes, SFX, or a codec outside LZMA2/Copy.
bool writeFastSeven (
    const QString&     part,
    const QStringList& inputs,
    const Pack&        s,
    const Engine&      engine,
    qint64*            inputBytes = nullptr
);
#else
inline bool writeFastSeven ( const QString&, const QStringList&, const Pack&, const Engine&, qint64* = nullptr )
{
    return false;
}
#endif
} // namespace az::detail
