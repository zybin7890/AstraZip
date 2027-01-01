#pragma once

#include <cstdint>
#ifdef __linux__
#include <sched.h>
#endif

namespace az::detail
{
// Reserve fast cores for CPU workers. Restore the calling thread on scope exit.
class WorkerPreference final
{
#ifdef _WIN32
    std::uintptr_t slot = 0;
    unsigned short group = 0;
    unsigned char previous = 0;
    bool selected = false;
#elif defined( __linux__ )
    cpu_set_t previous{};
    bool selected = false;
#endif

public:
#if defined( _WIN32 ) || defined( __linux__ )
    explicit WorkerPreference ( unsigned reserve = 0 ) noexcept;
    ~WorkerPreference ();
#else
    WorkerPreference () = default;
#endif
    WorkerPreference ( const WorkerPreference& ) = delete;
    WorkerPreference& operator= ( const WorkerPreference& ) = delete;
};
} // namespace az::detail
