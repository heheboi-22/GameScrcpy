// Linux thread naming, heap trim, and process uptime helpers.

#include "gs/platform/Thread.h"

#include <chrono>
#include <malloc.h>
#include <pthread.h>
#include <string>

namespace gs::platform {

namespace {

const auto gProcessStart = std::chrono::steady_clock::now();

}

void setCurrentThreadName(std::string_view name) noexcept
{
    // Linux pthread_setname_np allows up to 15 chars + NUL.
    char buf[16]{};
    const std::size_t n = name.size() < 15 ? name.size() : 15;
    for (std::size_t i = 0; i < n; ++i)
        buf[i] = name[i];
    ::pthread_setname_np(::pthread_self(), buf);
}

void setCurrentThreadRole(ThreadRole /*role*/) noexcept
{
}

bool keepTimerResolution() noexcept
{
    // Linux high-resolution timers are active by default.
    return true;
}

void returnFreeHeapMemory() noexcept
{
#ifdef __GLIBC__
    ::malloc_trim(0);
#endif
}

std::int64_t millisecondsSinceProcessStart() noexcept
{
    const auto elapsed = std::chrono::steady_clock::now() - gProcessStart;
    return std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
}

}
