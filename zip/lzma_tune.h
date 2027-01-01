#pragma once

#include "third_party/lzma/Lzma2Enc.h"

#include <algorithm>
#include <bit>
#include <functional>
#include <QString>
#include <vector>

namespace az
{
class Engine;
}

namespace az::detail
{
#ifdef Q_OS_LINUX
// MemAvailable constrained by all readable cgroup v2 ancestors. A
// negative result means that the hierarchy could not be verified.
qint64 linuxEncoderHeadroom ();
#endif
// Count the BT4 links and rounded hash in one allocation. Each
// container supplies the size of its input/output pair and extra slots.
struct WideLzmaPlan
{
    quint32 dictionary = 0;
    int     workers    = 0;
    int     fastBytes  = 0;
    quint32 cycles     = 0;
};

constexpr WideLzmaPlan wideLzmaPlan (
    int maxWorkers, qint64 budget, qint64 maxAllocation, qint64 buffers, qint64 reserve
)
{
    constexpr qint64 unit = 1 << 20;
    const auto fit = [ & ] ( int workers, int mib )
    {
        const quint32 dict = quint32 ( mib * unit );
        const qint64  tree = 8LL * dict + std::bit_ceil ( dict );
        // The hash includes fixed short-match tables in addition to BT4.
        return tree + unit <= maxAllocation && workers * ( tree + buffers ) + reserve <= budget;
    };
    // Prefer the largest dictionary that keeps the full queue busy.
    // Half-block history is still worth retaining with three workers.
    const int jobs = std::min ( 5, maxWorkers );
    if ( jobs >= 4 )
        for ( int mib : { 192, 152 } )
            if ( fit ( jobs, mib ) )
                return { quint32 ( mib * unit ), jobs, 96, 8 };
    for ( int n = jobs; n >= 3; --n )
        if ( fit ( n, 128 ) )
            return { 128 * unit, n, 64, 5 };
    // A quarter block is the minimum for parallel readers. Try a
    // shorter history before abandoning 256 MiB blocks completely.
    for ( int mib : { 96, 64 } )
        for ( int n = jobs; n >= ( mib == 96 ? 3 : 2 ); --n )
            if ( fit ( n, mib ) )
                return { quint32 ( mib * unit ), n, 96, 6 };
    return {};
}

// Size hints only. A missing or unhelpful plan leaves SDK block sizing intact.
std::vector<size_t> planLzmaBlocks (
    const QString& path, quint64 size, size_t block, size_t dict, const Engine& engine,
    const std::function<qint64 ( char*, qint64 )>& read
);
// Reuse the automatic 7z match settings for a standard XZ block. The
// return value is the independent block size in bytes, or 0 for defaults.
qint64 tuneXzBlocks ( const QString& path, qint64 size, int level, int workers, CLzma2EncProps& properties );
} // namespace az::detail
