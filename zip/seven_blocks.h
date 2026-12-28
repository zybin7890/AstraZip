#pragma once
#include "archive.h"
namespace az::detail
{
// Called in archive order. Only complete, independently decoded spans reach the consumer.
using SevenWrite = std::function<void ( int, const char*, size_t, bool )>;
#ifdef ASTRA_SYSTEM_LZMA2
inline int decodeSevenBlocks ( const Archive&, const Engine&, const SevenWrite& = {} )
{
    return 0;
}
#else
int decodeSevenBlocks ( const Archive& archive, const Engine& engine, const SevenWrite& write = {} );
#endif
}
