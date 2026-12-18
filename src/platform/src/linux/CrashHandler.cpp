// Linux POSIX crash signal handler writing crash folders and backtraces.

#include "gs/platform/CrashHandler.h"

#include <csignal>
#include <cstdlib>
#include <ctime>
#include <execinfo.h>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace gs::platform {

namespace {

std::filesystem::path gCrashDir;
std::filesystem::path gLogFile;

void handleCrashSignal(int sig)
{
    if (!gCrashDir.empty()) {
        std::time_t now = std::time(nullptr);
        std::tm tm{};
        ::gmtime_r(&now, &tm);
        char stamp[32]{};
        std::strftime(stamp, sizeof(stamp), "crash-%Y%m%d-%H%M%S", &tm);
        const auto folder = gCrashDir / stamp;
        std::error_code ec;
        std::filesystem::create_directories(folder, ec);
        const auto btPath = folder / "backtrace.txt";
        const int fd = ::open(btPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) {
            void* frames[64]{};
            const int count = ::backtrace(frames, 64);
            ::backtrace_symbols_fd(frames, count, fd);
            ::close(fd);
        }
        if (!gLogFile.empty() && std::filesystem::exists(gLogFile, ec)) {
            std::filesystem::copy_file(gLogFile, folder / gLogFile.filename(),
                                       std::filesystem::copy_options::overwrite_existing, ec);
        }
    }
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

}

bool installCrashHandler(const std::filesystem::path& directory, const std::filesystem::path& log)
{
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    gCrashDir = directory;
    gLogFile = log;
    std::signal(SIGSEGV, handleCrashSignal);
    std::signal(SIGABRT, handleCrashSignal);
    std::signal(SIGFPE, handleCrashSignal);
    std::signal(SIGILL, handleCrashSignal);
    std::signal(SIGBUS, handleCrashSignal);
    return true;
}

[[noreturn]] void crashOnPurpose() noexcept
{
    std::raise(SIGSEGV);
    std::abort();
}

}
