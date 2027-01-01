#pragma once

#include "seven_blocks.h"

namespace az::detail
{
enum class RarReader
{
    Handler,
    Command,
    LibArchive
};

RarReader linuxRarReader ( const Archive& a );
void readLinuxRar ( const Archive& a, const Engine& engine, const SevenWrite& write = {} );
} // namespace az::detail
