#include "HostProcess.h"
#include "linux/Container.h"

#include <fcntl.h>
#include <linux/landlock.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace gs::exthost::detail {

namespace {

int openPidFd(pid_t pid) noexcept
{
    if (pid <= 0) {
        return -1;
    }
    const int fd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
    if (fd >= 0) {
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    return fd;
}

void applyLandlock(const std::vector<std::string>& readOnlyDirs) noexcept
{
#if defined(SYS_landlock_create_ruleset) && defined(SYS_landlock_add_rule) && defined(SYS_landlock_restrict_self)
    constexpr std::uint64_t kHandledFs = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE |
                                         LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR |
                                         LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE |
                                         LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR |
                                         LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK |
                                         LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK |
                                         LANDLOCK_ACCESS_FS_MAKE_SYM;
    landlock_ruleset_attr attr{};
    attr.handled_access_fs = kHandledFs;
    const int ruleset = static_cast<int>(::syscall(SYS_landlock_create_ruleset, &attr, sizeof(attr), 0));
    if (ruleset < 0) {
        return;
    }
    const auto allowPath = [ruleset](const char* path, std::uint64_t dirAccess, std::uint64_t fileAccess) {
        const int fd = ::open(path, O_PATH | O_CLOEXEC);
        if (fd < 0) {
            return;
        }
        struct stat st{};
        if (::fstat(fd, &st) == 0) {
            landlock_path_beneath_attr rule{};
            rule.parent_fd = fd;
            rule.allowed_access = S_ISDIR(st.st_mode) ? dirAccess : fileAccess;
            ::syscall(SYS_landlock_add_rule, ruleset, LANDLOCK_RULE_PATH_BENEATH, &rule, 0);
        }
        ::close(fd);
    };
    constexpr std::uint64_t kReadExecDir =
        LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR | LANDLOCK_ACCESS_FS_EXECUTE;
    constexpr std::uint64_t kReadExecFile = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_EXECUTE;
    for (const std::string& dir : readOnlyDirs) {
        allowPath(dir.c_str(), kReadExecDir, kReadExecFile);
    }
    allowPath("/dev/null", 0, LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE);
    ::syscall(SYS_landlock_restrict_self, ruleset, 0);
    ::close(ruleset);
#else
    (void)readOnlyDirs;
#endif
}

}

struct HostProcess::Impl {
    pid_t pid = -1;
    int pidfd = -1;
    bool reaped = false;
    std::uint32_t code = 0;
};

HostProcess::HostProcess(Impl* impl) noexcept
    : m_impl(impl)
{
}

HostProcess::~HostProcess()
{
    close();
}

HostProcess::HostProcess(HostProcess&& other) noexcept
    : m_impl(std::exchange(other.m_impl, nullptr))
{
}

HostProcess& HostProcess::operator=(HostProcess&& other) noexcept
{
    if (this != &other) {
        close();
        m_impl = std::exchange(other.m_impl, nullptr);
    }
    return *this;
}

std::optional<HostProcess> HostProcess::launch(const HostedOptions& options, Channel& channel, std::string& problem)
{
    const std::vector<IpcHandle> handles = channel.childHandles();
    if (handles.size() != 4) {
        problem = "the channel handles for gs-exthost are incomplete";
        return std::nullopt;
    }
    const pid_t parentPid = ::getpid();
    const std::string programPath = options.program.string();
    const std::string crashesPath = options.crashes.string();
    const std::string logPath = options.logFile.string();
    const bool contained = !options.container.empty();

    std::vector<std::string> readOnlyDirs;
    std::vector<std::string> bareEnv;
    if (contained) {
        readOnlyDirs = {"/usr", "/lib", "/lib64", "/etc", "/proc/self"};
        const auto addPath = [&readOnlyDirs](const std::filesystem::path& p) {
            if (p.empty()) {
                return;
            }
            std::error_code ec;
            const std::filesystem::path canonical = std::filesystem::weakly_canonical(p, ec);
            readOnlyDirs.push_back((!ec && !canonical.empty() ? canonical : p).string());
        };
        addPath(options.program.parent_path());
        addPath(options.dll.parent_path());
        addPath(options.readable);
        {
            const std::filesystem::path shareDir = containerShareDir(options.container);
            std::error_code ec;
            std::filesystem::create_directories(shareDir, ec);
            if (!ec) {
                ::chmod(shareDir.c_str(), 0700);
                addPath(shareDir);
            }
        }
        bareEnv.emplace_back("PATH=/usr/bin:/bin");
        if (const char* ldPath = std::getenv("LD_LIBRARY_PATH"); ldPath != nullptr && *ldPath != '\0') {
            bareEnv.push_back(std::string("LD_LIBRARY_PATH=") + ldPath);
        }
    }

    std::vector<IpcHandle> childTargetFds{3, 4, 5, 6};
    const std::string channelArg = formatHandles(childTargetFds);
    const std::string parentArg = std::to_string(parentPid);

    const pid_t child = ::fork();
    if (child < 0) {
        problem = "gs-exthost could not be started (fork failed)";
        return std::nullopt;
    }
    if (child == 0) {
        ::prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (::getppid() != parentPid) {
            ::_exit(126);
        }
        if (contained) {
            ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
            const rlimit noCore{0, 0};
            ::setrlimit(RLIMIT_CORE, &noCore);
            applyLandlock(readOnlyDirs);
        }

        // Move all 4 inherited FDs above target range [3..6] first to avoid clobbering.
        constexpr int kTempBase = 7;
        int tempFds[4] = {-1, -1, -1, -1};
        for (std::size_t i = 0; i < 4; ++i) {
            tempFds[i] = ::fcntl(static_cast<int>(handles[i]), F_DUPFD_CLOEXEC, kTempBase);
            if (tempFds[i] < 0) {
                ::_exit(126);
            }
        }
        for (int i = 0; i < 4; ++i) {
            if (::dup2(tempFds[i], 3 + i) < 0) {
                ::_exit(126);
            }
        }
        for (int i = 0; i < 4; ++i) {
            ::close(tempFds[i]);
        }

        std::vector<std::string> args;
        args.push_back(programPath);
        args.push_back("--channel");
        args.push_back(channelArg);
        if (contained) {
            args.push_back("--sandbox");
            args.push_back("restricted");
        } else {
            args.push_back("--parent");
            args.push_back(parentArg);
            if (!crashesPath.empty()) {
                args.push_back("--crashes");
                args.push_back(crashesPath);
                args.push_back("--log");
                args.push_back(logPath);
            }
        }
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (std::string& arg : args) {
            argv.push_back(arg.data());
        }
        argv.push_back(nullptr);
        if (contained) {
            std::vector<char*> envp;
            envp.reserve(bareEnv.size() + 1);
            for (std::string& entry : bareEnv) {
                envp.push_back(entry.data());
            }
            envp.push_back(nullptr);
            ::execve(programPath.c_str(), argv.data(), envp.data());
        } else {
            ::execv(programPath.c_str(), argv.data());
        }
        ::_exit(127);
    }

    channel.closeChildEndpoints();
    const int pidfd = openPidFd(child);
    if (pidfd < 0) {
        ::kill(child, SIGKILL);
        int status = 0;
        ::waitpid(child, &status, 0);
        problem = "gs-exthost process monitor could not be opened";
        return std::nullopt;
    }
    return HostProcess(new Impl{child, pidfd, false, 0});
}

bool HostProcess::valid() const noexcept
{
    return m_impl != nullptr && m_impl->pid > 0;
}

IpcHandle HostProcess::waitHandle() const noexcept
{
    return m_impl != nullptr && m_impl->pidfd >= 0 ? static_cast<IpcHandle>(m_impl->pidfd) : kInvalidHandle;
}

IpcHandle HostProcess::peerHandle() const noexcept
{
    return kInvalidHandle;
}

void HostProcess::terminate() noexcept
{
    if (m_impl != nullptr && m_impl->pid > 0 && !m_impl->reaped) {
        ::kill(m_impl->pid, SIGKILL);
    }
}

bool HostProcess::waitForExit(std::chrono::milliseconds timeout) noexcept
{
    if (m_impl == nullptr || m_impl->pid <= 0 || m_impl->reaped) {
        return true;
    }
    pollfd pfd{};
    pfd.fd = m_impl->pidfd;
    pfd.events = POLLIN;
    const int ms = static_cast<int>(std::max<std::int64_t>(timeout.count(), 0));
    for (;;) {
        const int rc = ::poll(&pfd, 1, ms);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        if (rc > 0) {
            int status = 0;
            if (::waitpid(m_impl->pid, &status, WNOHANG) == m_impl->pid) {
                m_impl->reaped = true;
                m_impl->code = WIFEXITED(status) ? static_cast<std::uint32_t>(WEXITSTATUS(status))
                                                 : (WIFSIGNALED(status) ? 128u + static_cast<std::uint32_t>(WTERMSIG(status)) : 0u);
            }
            return true;
        }
        return false;
    }
}

std::uint32_t HostProcess::exitCode() noexcept
{
    if (m_impl == nullptr || m_impl->pid <= 0) {
        return 0;
    }
    if (!m_impl->reaped) {
        int status = 0;
        if (::waitpid(m_impl->pid, &status, 0) == m_impl->pid) {
            m_impl->reaped = true;
            m_impl->code = WIFEXITED(status) ? static_cast<std::uint32_t>(WEXITSTATUS(status))
                                             : (WIFSIGNALED(status) ? 128u + static_cast<std::uint32_t>(WTERMSIG(status)) : 0u);
        }
    }
    return m_impl->code;
}

void HostProcess::close() noexcept
{
    if (m_impl != nullptr) {
        if (m_impl->pid > 0 && !m_impl->reaped) {
            int status = 0;
            if (::waitpid(m_impl->pid, &status, WNOHANG) == 0) {
                ::kill(m_impl->pid, SIGKILL);
                ::waitpid(m_impl->pid, &status, 0);
            }
            m_impl->reaped = true;
        }
        if (m_impl->pidfd >= 0) {
            ::close(m_impl->pidfd);
        }
        delete m_impl;
        m_impl = nullptr;
    }
}

bool HostProcess::isSessionEndExit(std::uint32_t) noexcept
{
    return false;
}

ParentWatch::~ParentWatch()
{
    close();
}

ParentWatch::ParentWatch(ParentWatch&& other) noexcept
    : m_handle(std::exchange(other.m_handle, kInvalidHandle))
{
}

ParentWatch& ParentWatch::operator=(ParentWatch&& other) noexcept
{
    if (this != &other) {
        close();
        m_handle = std::exchange(other.m_handle, kInvalidHandle);
    }
    return *this;
}

ParentWatch ParentWatch::open(std::uint64_t parentId) noexcept
{
    if (parentId == 0) {
        return {};
    }
    const int fd = openPidFd(static_cast<pid_t>(parentId));
    return fd >= 0 ? ParentWatch(static_cast<IpcHandle>(fd)) : ParentWatch{};
}

void ParentWatch::close() noexcept
{
    closeHandle(m_handle);
}

void prepareServerProcess() noexcept
{
    std::signal(SIGPIPE, SIG_IGN);
}

}
