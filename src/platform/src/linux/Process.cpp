#include "gs/platform/Process.h"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char** environ;

namespace gs::platform {

ProcessResult runProcess(const std::filesystem::path& executable,
                         std::span<const std::string> args,
                         std::chrono::milliseconds timeout,
                         const std::stop_token& stop)
{
    ProcessResult result;
    std::string exeStr = executable.string();
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back(exeStr);
    for (const auto& a : args) {
        storage.push_back(a);
    }
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (auto& s : storage) {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions{};
    ::posix_spawn_file_actions_init(&actions);
    ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);

    pid_t pid = -1;
    const int rc = ::posix_spawnp(&pid, exeStr.c_str(), &actions, nullptr, argv.data(), environ);
    ::posix_spawn_file_actions_destroy(&actions);
    if (rc != 0) {
        result.osError = static_cast<std::uint32_t>(rc);
        return result;
    }
    result.started = true;

    const std::stop_callback cancel(stop, [pid] {
        ::kill(pid, SIGTERM);
    });

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    int status = 0;
    while (true) {
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            if (WIFEXITED(status)) {
                result.exitCode = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                result.exitCode = 128 + WTERMSIG(status);
            }
            if (stop.stop_requested()) {
                result.cancelled = true;
            }
            return result;
        }
        if (w < 0 && errno != EINTR) {
            result.osError = static_cast<std::uint32_t>(errno);
            return result;
        }
        if (stop.stop_requested()) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            result.cancelled = true;
            return result;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            result.timedOut = true;
            return result;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const int sleepMs = static_cast<int>(std::min<std::int64_t>(remaining.count(), 15));
        ::poll(nullptr, 0, sleepMs > 0 ? sleepMs : 1);
    }
}

ProcessCaptureResult runProcessCapture(const std::filesystem::path& executable,
                                       std::span<const std::string> args,
                                       const std::filesystem::path& workingDirectory,
                                       std::chrono::milliseconds timeout)
{
    ProcessCaptureResult result;
    int pipeFds[2] = {-1, -1};
    if (::pipe2(pipeFds, O_CLOEXEC) != 0) {
        return result;
    }

    std::string exeStr = executable.string();
    std::vector<std::string> storage;
    storage.reserve(args.size() + 1);
    storage.push_back(exeStr);
    for (const auto& a : args) {
        storage.push_back(a);
    }
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (auto& s : storage) {
        argv.push_back(s.data());
    }
    argv.push_back(nullptr);

    posix_spawn_file_actions_t actions{};
    ::posix_spawn_file_actions_init(&actions);
    if (!workingDirectory.empty()) {
        ::posix_spawn_file_actions_addchdir_np(&actions, workingDirectory.c_str());
    }
    ::posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDOUT_FILENO);
    ::posix_spawn_file_actions_adddup2(&actions, pipeFds[1], STDERR_FILENO);
    ::posix_spawn_file_actions_addclose(&actions, pipeFds[0]);
    ::posix_spawn_file_actions_addclose(&actions, pipeFds[1]);

    pid_t pid = -1;
    const int rc = ::posix_spawnp(&pid, exeStr.c_str(), &actions, nullptr, argv.data(), environ);
    ::posix_spawn_file_actions_destroy(&actions);
    ::close(pipeFds[1]);
    if (rc != 0) {
        ::close(pipeFds[0]);
        return result;
    }
    result.started = true;

    const int readFd = pipeFds[0];
    std::thread reader([readFd, &output = result.output] {
        char buffer[4096];
        for (;;) {
            const ssize_t n = ::read(readFd, buffer, sizeof(buffer));
            if (n > 0) {
                output.append(buffer, static_cast<std::size_t>(n));
            } else if (n == 0 || errno != EINTR) {
                break;
            }
        }
    });

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    int status = 0;
    bool exited = false;
    while (!exited) {
        const pid_t w = ::waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            exited = true;
            break;
        }
        if (w < 0 && errno != EINTR) {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (timeout.count() >= 0 && now >= deadline) {
            result.timedOut = true;
            ::kill(pid, SIGKILL);
            ::waitpid(pid, &status, 0);
            exited = true;
            break;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const int sleepMs = timeout.count() < 0 ? 15 : static_cast<int>(std::min<std::int64_t>(remaining.count(), 15));
        ::poll(nullptr, 0, sleepMs > 0 ? sleepMs : 1);
    }

    if (exited) {
        if (WIFEXITED(status)) {
            result.exitCode = WEXITSTATUS(status);
        } else if (WIFSIGNALED(status)) {
            result.exitCode = 128 + WTERMSIG(status);
        } else {
            result.exitCode = 1;
        }
    } else {
        result.exitCode = 1;
    }

    reader.join();
    ::close(readFd);
    return result;
}

std::optional<std::string> environmentVariable(std::string_view name)
{
    if (name.empty()) {
        return std::nullopt;
    }
    std::string key(name);
    const char* value = std::getenv(key.c_str());
    if (value == nullptr) {
        return std::nullopt;
    }
    return std::string(value);
}

std::filesystem::path executableDirectory()
{
    std::vector<char> buffer(PATH_MAX);
    for (;;) {
        const ssize_t len = ::readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (len < 0) {
            return {};
        }
        if (static_cast<std::size_t>(len) < buffer.size()) {
            return std::filesystem::path(std::string(buffer.data(), static_cast<std::size_t>(len))).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::filesystem::path appDataDirectory()
{
    if (const auto xdg = environmentVariable("XDG_DATA_HOME"); xdg && !xdg->empty()) {
        return std::filesystem::path(*xdg) / "GameScrcpy";
    }
    if (const auto home = environmentVariable("HOME"); home && !home->empty()) {
        return std::filesystem::path(*home) / ".local" / "share" / "GameScrcpy";
    }
    return {};
}

std::string executableName(std::string_view baseName)
{
    return std::string(baseName);
}

[[noreturn]] void terminateCurrentProcess(int exitCode) noexcept
{
    ::_exit(exitCode);
}

}
