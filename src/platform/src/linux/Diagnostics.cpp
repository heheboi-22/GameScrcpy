// Linux thread ID and stack trace diagnostics.

#include "gs/platform/Diagnostics.h"

#include <dlfcn.h>
#include <execinfo.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace gs::platform {

std::uint32_t currentThreadId() noexcept
{
    return static_cast<std::uint32_t>(::syscall(SYS_gettid));
}

void prepareStackWalk() noexcept
{
}

std::vector<StackFrame> stackOfThread(std::uint32_t threadId, std::size_t limit)
{
    std::vector<StackFrame> frames;
    if (limit == 0 || threadId != currentThreadId())
        return frames;

    std::vector<void*> raw(limit);
    const int count = ::backtrace(raw.data(), static_cast<int>(limit));
    if (count <= 0)
        return frames;

    frames.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        StackFrame f{};
        f.address = reinterpret_cast<std::uintptr_t>(raw[static_cast<std::size_t>(i)]);
        Dl_info info{};
        if (::dladdr(raw[static_cast<std::size_t>(i)], &info) != 0) {
            if (info.dli_fname)
                f.module = info.dli_fname;
            if (info.dli_fbase)
                f.moduleOffset = f.address - reinterpret_cast<std::uintptr_t>(info.dli_fbase);
            if (info.dli_sname)
                f.symbol = info.dli_sname;
            if (info.dli_saddr)
                f.symbolOffset = f.address - reinterpret_cast<std::uintptr_t>(info.dli_saddr);
        }
        frames.push_back(std::move(f));
    }
    return frames;
}

}
