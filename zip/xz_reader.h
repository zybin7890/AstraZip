#pragma once

#include "archive.h"

namespace az::detail
{
// Zero leaves the staging directory untouched and selects the existing reader.
// An empty stage verifies the same bytes without creating an output file.
#ifdef ASTRA_NATIVE_7Z_ENC
int decodeXzBlocks ( const Archive& archive, const Engine& engine, const QString& stage = {} );
#else
inline int decodeXzBlocks ( const Archive&, const Engine&, const QString& = {} )
{
    return 0;
}
#endif
} // namespace az::detail
