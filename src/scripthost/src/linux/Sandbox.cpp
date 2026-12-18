#include "Sandbox.h"

#include "Pipe.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <format>
#include <string>
#include <vector>

namespace gs::scripthost::detail {

namespace {

std::string failure(std::string_view what, int err)
{
    return std::format("{} (error {}: {})", what, err, std::strerror(err));
}

int openPidFd(pid_t pid) noexcept
{
#ifdef SYS_pidfd_open
    return static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
#else
    (void)pid;
    return -1;
#endif
}

class LinuxSandboxProcess final : public SandboxProcess
{
public:
    explicit LinuxSandboxProcess(pid_t pid) noexcept
        : m_pid(pid)
        , m_pidfd(openPidFd(pid))
    {
    }

    ~LinuxSandboxProcess() override
    {
        if (m_pidfd >= 0) {
            ::close(m_pidfd);
        }
        if (m_pid > 0 && !m_reaped) {
            int status = 0;
            ::waitpid(m_pid, &status, WNOHANG);
        }
    }

    void terminate() noexcept override
    {
        if (m_pid > 0 && !m_reaped) {
            ::kill(m_pid, SIGKILL);
        }
    }

    bool waitForExit(std::chrono::milliseconds timeout, std::uint32_t& exitCode) noexcept override
    {
        if (m_pid <= 0) {
            exitCode = 0;
            return true;
        }
        if (m_reaped) {
            exitCode = m_exitCode;
            return true;
        }
        int status = 0;
        const pid_t immediate = ::waitpid(m_pid, &status, WNOHANG);
        if (immediate == m_pid) {
            recordStatus(status);
            exitCode = m_exitCode;
            return true;
        }
        if (timeout.count() == 0) {
            return false;
        }
        if (m_pidfd >= 0) {
            pollfd pfd{};
            pfd.fd = m_pidfd;
            pfd.events = POLLIN;
            const auto ms = static_cast<int>(timeout.count());
            int ready = 0;
            do {
                ready = ::poll(&pfd, 1, ms);
            } while (ready < 0 && errno == EINTR);
            if (ready > 0) {
                const pid_t reaped = ::waitpid(m_pid, &status, WNOHANG);
                if (reaped == m_pid) {
                    recordStatus(status);
                    exitCode = m_exitCode;
                    return true;
                }
            }
            return false;
        }
        // Fallback if pidfd_open is unavailable: blocking waitpid only when already killed.
        const pid_t waited = ::waitpid(m_pid, &status, 0);
        if (waited == m_pid) {
            recordStatus(status);
            exitCode = m_exitCode;
            return true;
        }
        return false;
    }

    [[nodiscard]] std::uint32_t pid() const noexcept override
    {
        return m_pid > 0 ? static_cast<std::uint32_t>(m_pid) : 0;
    }

private:
    void recordStatus(int status) noexcept
    {
        m_reaped = true;
        if (WIFEXITED(status)) {
            m_exitCode = static_cast<std::uint32_t>(WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            m_exitCode = 128U + static_cast<std::uint32_t>(WTERMSIG(status));
        } else {
            m_exitCode = 1;
        }
    }

    pid_t m_pid = -1;
    int m_pidfd = -1;
    bool m_reaped = false;
    std::uint32_t m_exitCode = 0;
};

bool dupToTarget(int fromFd, int targetFd) noexcept
{
    if (fromFd == targetFd) {
        const int flags = ::fcntl(targetFd, F_GETFD);
        return flags >= 0 && ::fcntl(targetFd, F_SETFD, flags & ~FD_CLOEXEC) == 0;
    }
    return ::dup2(fromFd, targetFd) == targetFd;
}

}

std::optional<Launched> launch(const std::filesystem::path& program, SandboxMode mode,
                               std::span<const std::string> extraArgs, std::string& problem)
{
    int toChild[2]{-1, -1};
    int fromChild[2]{-1, -1};
    if (::pipe2(toChild, O_CLOEXEC) != 0 || ::pipe2(fromChild, O_CLOEXEC) != 0) {
        const int err = errno;
        if (toChild[0] >= 0) ::close(toChild[0]);
        if (toChild[1] >= 0) ::close(toChild[1]);
        if (fromChild[0] >= 0) ::close(fromChild[0]);
        if (fromChild[1] >= 0) ::close(fromChild[1]);
        problem = failure("the pipes to gs-scripthost could not be made", err);
        return std::nullopt;
    }

    constexpr int kChildInFd = 3;
    constexpr int kChildOutFd = 4;

    const std::string programPath = program.string();
    const std::string channelArg = handleText(kChildInFd, kChildOutFd);
    const std::string modeArg = mode == SandboxMode::AppContainer ? "appcontainer"
                                : mode == SandboxMode::Restricted ? "restricted"
                                                                  : "none";

    std::vector<std::string> ownedArgs;
    ownedArgs.reserve(5 + extraArgs.size());
    ownedArgs.push_back(programPath);
    ownedArgs.push_back("--channel");
    ownedArgs.push_back(channelArg);
    ownedArgs.push_back("--sandbox-mode");
    ownedArgs.push_back(modeArg);
    for (const std::string& arg : extraArgs) {
        ownedArgs.push_back(arg);
    }

    std::vector<char*> argv;
    argv.reserve(ownedArgs.size() + 1);
    for (std::string& arg : ownedArgs) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        const int err = errno;
        ::close(toChild[0]);
        ::close(toChild[1]);
        ::close(fromChild[0]);
        ::close(fromChild[1]);
        problem = failure("gs-scripthost could not be started", err);
        return std::nullopt;
    }

    if (pid == 0) {
        ::prctl(PR_SET_PDEATHSIG, SIGKILL);

        int inFd = toChild[0];
        int outFd = fromChild[1];
        ::close(toChild[1]);
        ::close(fromChild[0]);

        // Move both descriptors above kChildOutFd so dup2 and close can never collide.
        if (inFd <= kChildOutFd) {
            const int moved = ::fcntl(inFd, F_DUPFD_CLOEXEC, kChildOutFd + 1);
            if (moved < 0) {
                ::_exit(127);
            }
            ::close(inFd);
            inFd = moved;
        }
        if (outFd <= kChildOutFd) {
            const int moved = ::fcntl(outFd, F_DUPFD_CLOEXEC, kChildOutFd + 1);
            if (moved < 0) {
                ::_exit(127);
            }
            ::close(outFd);
            outFd = moved;
        }
        if (!dupToTarget(inFd, kChildInFd) || !dupToTarget(outFd, kChildOutFd)) {
            ::_exit(127);
        }
        ::close(inFd);
        ::close(outFd);

        // Redirect stdin/stdout/stderr to /dev/null and close extra fds.
        const int devNull = ::open("/dev/null", O_RDWR);
        if (devNull >= 0) {
            ::dup2(devNull, STDIN_FILENO);
            ::dup2(devNull, STDOUT_FILENO);
            ::dup2(devNull, STDERR_FILENO);
            if (devNull > STDERR_FILENO && devNull != kChildInFd && devNull != kChildOutFd) {
                ::close(devNull);
            }
        }

        ::execv(programPath.c_str(), argv.data());
        ::_exit(127);
    }

    ::close(toChild[0]);
    ::close(fromChild[1]);

    return Launched{
        .process = std::make_unique<LinuxSandboxProcess>(pid),
        .toChild = static_cast<PipeHandle>(toChild[1]),
        .fromChild = static_cast<PipeHandle>(fromChild[0]),
        .id = static_cast<std::uint32_t>(pid),
        .mode = mode,
        .ui = UiRestriction{.state = UiRestrictionState::Applied, .error = 0},
    };
}

void closeLaunched(Launched& launched) noexcept
{
    launched.process.reset();
    if (launched.toChild != kInvalidPipe) {
        ::close(static_cast<int>(launched.toChild));
        launched.toChild = kInvalidPipe;
    }
    if (launched.fromChild != kInvalidPipe) {
        ::close(static_cast<int>(launched.fromChild));
        launched.fromChild = kInvalidPipe;
    }
    launched = Launched{};
}

}
