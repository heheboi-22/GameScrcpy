#include "ProcessMetrics.h"

#if defined(_WIN32)
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#else
#include <filesystem>
#include <fstream>
#include <string>
#endif

namespace gs::stability {

namespace {

#if defined(_WIN32)
std::uint64_t threadCount()
{
    const HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return 0;
    }
    const DWORD self = ::GetCurrentProcessId();
    THREADENTRY32 entry{};
    entry.dwSize = sizeof entry;
    std::uint64_t count = 0;
    for (BOOL more = ::Thread32First(snapshot, &entry); more != FALSE; more = ::Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID == self) {
            ++count;
        }
    }
    ::CloseHandle(snapshot);
    return count;
}
#endif

}

ProcessSample sampleProcess()
{
    ProcessSample sample;
#if defined(_WIN32)
    DWORD handles = 0;
    if (::GetProcessHandleCount(::GetCurrentProcess(), &handles) != FALSE) {
        sample.handles = handles;
    }
    sample.threads = threadCount();
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof memory;
    if (::GetProcessMemoryInfo(::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),
                               sizeof memory) != FALSE) {
        sample.privateBytes = memory.PrivateUsage;
        sample.workingSet = memory.WorkingSetSize;
    }
#else
    std::error_code ec;
    std::uint64_t fds = 0;
    for (const auto& _ : std::filesystem::directory_iterator("/proc/self/fd", ec)) {
        (void)_;
        ++fds;
    }
    sample.handles = fds;
    std::ifstream status("/proc/self/status");
    std::string key;
    while (status >> key) {
        if (key == "Threads:") {
            status >> sample.threads;
        } else if (key == "VmRSS:") {
            std::uint64_t kb = 0;
            status >> kb;
            sample.workingSet = kb * 1024;
        } else if (key == "VmData:") {
            std::uint64_t kb = 0;
            status >> kb;
            sample.privateBytes = kb * 1024;
        }
        status.ignore(4096, '\n');
    }
#endif
    return sample;
}

}
