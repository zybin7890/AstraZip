#include "worker_cpu.h"

#ifdef _WIN32
#include <atomic>
#include <bit>
#include <memory>
#include <new>
#include <windows.h>

namespace az::detail
{
namespace
{
using Mask = std::uintptr_t;

struct PerformanceCores
{
    Mask  mask = 0;
    ULONG ids[ 8 * sizeof ( Mask ) ]{};
};

PerformanceCores performanceCores () noexcept
{
    // The mask is group-local. Leave cross-group placement to Windows.
    if ( GetActiveProcessorGroupCount () != 1 )
        return {};
    ULONG size = 0;
    GetSystemCpuSetInformation ( nullptr, 0, &size, GetCurrentProcess (), 0 );
    if ( !size )
        return {};
    auto data = std::unique_ptr<BYTE[]> ( new ( std::nothrow ) BYTE[ size ] );
    if ( !data || !GetSystemCpuSetInformation (
                      reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION> ( data.get () ), size, &size, GetCurrentProcess (), 0
                  ) )
        return {};
    BYTE             low = 255, high = 0;
    Mask             cores = 0;
    PerformanceCores preferred;
    for ( ULONG i = 0; i < size; )
    {
        const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*> ( data.get () + i );
        if ( size - i < sizeof ( *info ) || info->Size < sizeof ( *info ) || info->Size > size - i )
            return {};
        i += info->Size;
        if ( info->Type != CpuSetInformation )
            continue;
        const auto& cpu = info->CpuSet;
        if ( cpu.Group || cpu.LogicalProcessorIndex >= 8 * sizeof ( Mask ) || cpu.CoreIndex >= 8 * sizeof ( Mask )
             || ( cpu.Allocated && !cpu.AllocatedToTargetProcess ) )
            continue;
        if ( cpu.EfficiencyClass < low )
            low = cpu.EfficiencyClass;
        if ( cpu.EfficiencyClass > high )
        {
            high = cpu.EfficiencyClass;
            cores = preferred.mask = 0;
        }
        const Mask physical = Mask ( 1 ) << cpu.CoreIndex;
        if ( cpu.EfficiencyClass == high && !( cores & physical ) )
        {
            cores |= physical;
            preferred.mask |= Mask ( 1 ) << cpu.LogicalProcessorIndex;
            preferred.ids[ cpu.LogicalProcessorIndex ] = cpu.Id;
        }
    }
    return high > low ? preferred : PerformanceCores{};
}

std::atomic<Mask> busy{ 0 };
thread_local bool assigned = false;
} // namespace

WorkerPreference::WorkerPreference ( unsigned reserve ) noexcept
{
    static const auto preferred = performanceCores ();
    if ( !preferred.mask || assigned )
        return;
    // Respect app- and thread-specific CPU set restrictions as well as hard affinity.
    GROUP_AFFINITY allowed{};
    ULONG count = 0;
    if ( !GetThreadGroupAffinity ( GetCurrentThread (), &allowed ) || allowed.Group
         || !GetProcessDefaultCpuSets ( GetCurrentProcess (), nullptr, 0, &count ) || count
         || !GetThreadSelectedCpuSets ( GetCurrentThread (), nullptr, 0, &count ) || count )
        return;
    const Mask eligible = preferred.mask & allowed.Mask;
    auto used = busy.load ( std::memory_order_relaxed );
    while ( const Mask free = eligible & ~used )
    {
        if ( unsigned ( std::popcount ( free ) ) <= reserve )
            return;
        const Mask bit = free & ( 0 - free );
        if ( !busy.compare_exchange_weak ( used, used | bit, std::memory_order_relaxed ) )
            continue;
        PROCESSOR_NUMBER target{ 0, static_cast<BYTE> ( std::countr_zero ( bit ) ), 0 }, old{};
        if ( SetThreadIdealProcessorEx ( GetCurrentThread (), &target, &old ) )
        {
            // The ideal processor alone is frequently ignored for background
            // workers. Select the allowed performance cores as a group so the
            // scheduler can still move work between them. Extra workers keep
            // the original unrestricted CPU selection.
            ULONG ids[ 8 * sizeof ( Mask ) ];
            for ( Mask bits = eligible; bits; bits &= bits - 1 )
                ids[ count++ ] = preferred.ids[ std::countr_zero ( bits ) ];
            selected = SetThreadSelectedCpuSets ( GetCurrentThread (), ids, count ) != 0;
            previous = old.Number;
            group = old.Group;
            slot = bit;
            assigned = true;
        }
        else
            busy.fetch_and ( ~bit, std::memory_order_relaxed );
        return;
    }
}

WorkerPreference::~WorkerPreference ()
{
    if ( !slot )
        return;
    if ( selected )
        SetThreadSelectedCpuSets ( GetCurrentThread (), nullptr, 0 );
    PROCESSOR_NUMBER old{ group, previous, 0 };
    SetThreadIdealProcessorEx ( GetCurrentThread (), &old, nullptr );
    busy.fetch_and ( ~slot, std::memory_order_relaxed );
    assigned = false;
}
} // namespace az::detail

#elif defined( __linux__ )
#include <atomic>
#include <cstdio>

namespace az::detail
{
namespace
{
// Hybrid Intel systems expose the two scheduling classes as PMU CPU lists.
// Don't infer core types from CPU numbers or instantaneous clock speeds.
bool readCpuList ( const char* path, cpu_set_t& result ) noexcept
{
    CPU_ZERO ( &result );
    FILE* f = std::fopen ( path, "re" );
    if ( !f )
        return false;
    bool valid = false;
    for ( ;; )
    {
        unsigned first, last;
        const int parts = std::fscanf ( f, "%u-%u", &first, &last );
        if ( parts < 1 )
            break;
        if ( parts == 1 )
            last = first;
        if ( first > last || last >= CPU_SETSIZE )
            break;
        for ( unsigned i = first; i <= last; ++i )
            CPU_SET ( i, &result );
        const int end = std::fgetc ( f );
        if ( end == ',' )
            continue;
        valid = end == '\n' || ( end == EOF && !std::ferror ( f ) );
        break;
    }
    std::fclose ( f );
    return valid;
}

struct HybridCpus
{
    cpu_set_t fast{}, efficient{};
    bool hybrid = readCpuList ( "/sys/bus/event_source/devices/cpu_core/cpus", fast )
               && readCpuList ( "/sys/bus/event_source/devices/cpu_atom/cpus", efficient );
};
std::atomic<unsigned> busy{ 0 };
} // namespace

WorkerPreference::WorkerPreference ( unsigned reserve ) noexcept
{
    // A new pthread inherits its creator's affinity. Leave the coordinator
    // and each dual-thread encoder unrestricted, and prefer its match finder.
    if ( reserve )
        return;
    static const HybridCpus cpus;
    if ( !cpus.hybrid || sched_getaffinity ( 0, sizeof ( previous ), &previous ) )
        return;
    cpu_set_t allowed, other;
    CPU_AND ( &allowed, &previous, &cpus.fast );
    CPU_AND ( &other, &previous, &cpus.efficient );
    const unsigned count = unsigned ( CPU_COUNT ( &allowed ) );
    if ( !count || !CPU_COUNT ( &other ) || CPU_EQUAL ( &allowed, &previous ) )
        return;
    if ( busy.fetch_add ( 1, std::memory_order_relaxed ) < count )
        selected = sched_setaffinity ( 0, sizeof ( allowed ), &allowed ) == 0;
    if ( !selected )
        busy.fetch_sub ( 1, std::memory_order_relaxed );
}

WorkerPreference::~WorkerPreference ()
{
    if ( selected )
    {
        sched_setaffinity ( 0, sizeof ( previous ), &previous );
        busy.fetch_sub ( 1, std::memory_order_relaxed );
    }
}
} // namespace az::detail
#endif

#if defined( _WIN32 ) || defined( __linux__ )
// MtCoder uses its own dedicated threads, outside Qt's worker pools.
extern "C" void azPreferEncoderThread ( unsigned reserve )
{
    thread_local const az::detail::WorkerPreference preference ( reserve );
}
#endif
