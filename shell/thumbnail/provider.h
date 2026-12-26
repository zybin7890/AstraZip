#pragma once
// clang-format off
#include <windows.h>
#include <thumbcache.h>
#include <propsys.h>
// clang-format on

// Independent identifiers let the user remove either file type separately.
inline constexpr GUID zipId{ 0x642a6584, 0x48b8, 0x4da8, { 0xbd, 0xb9, 0x3a, 0x52, 0xc7, 0xce, 0x09, 0x31 } };
inline constexpr GUID cbzId{ 0x642a6584, 0x48b8, 0x4da8, { 0xbd, 0xb9, 0x3a, 0x52, 0xc7, 0xce, 0x09, 0x32 } };
HRESULT               cover ( IStream* stream, UINT cx, HBITMAP* bitmap, WTS_ALPHATYPE* alpha );
