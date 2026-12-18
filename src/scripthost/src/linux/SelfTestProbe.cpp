#include "SelfTestProbe.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <vector>

extern char** environ;

namespace gs::scripthost::detail {

namespace {

constexpr int kSocketWaitMs = 2000;

#if defined(__x86_64__)
constexpr std::uint32_t kAuditArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr std::uint32_t kAuditArch = AUDIT_ARCH_AARCH64;
#else
constexpr std::uint32_t kAuditArch = 0;
#endif

void denySyscall(std::vector<sock_filter>& filter, std::uint32_t nr, int err)
{
    filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1));
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (static_cast<std::uint32_t>(err) & SECCOMP_RET_DATA)));
}

}

void applyChildSandbox(SandboxMode mode) noexcept
{
    if (mode == SandboxMode::None || kAuditArch == 0) {
        return;
    }
    if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        return;
    }

    std::vector<sock_filter> filter;
    filter.reserve(32);

    // Verify architecture.
    filter.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<std::uint32_t>(offsetof(seccomp_data, arch))));
    filter.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kAuditArch, 1, 0));
    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS));

    // Load syscall number.
    filter.push_back(BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<std::uint32_t>(offsetof(seccomp_data, nr))));

    // Block filesystem opens (logic runs purely in memory from packed files).
#ifdef __NR_open
    denySyscall(filter, __NR_open, EACCES);
#endif
#ifdef __NR_openat
    denySyscall(filter, __NR_openat, EACCES);
#endif
#ifdef __NR_openat2
    denySyscall(filter, __NR_openat2, EACCES);
#endif

    // Block spawning external programs.
#ifdef __NR_execve
    denySyscall(filter, __NR_execve, EPERM);
#endif
#ifdef __NR_execveat
    denySyscall(filter, __NR_execveat, EPERM);
#endif

    // In AppContainer-equivalent mode, also block network access.
    if (mode == SandboxMode::AppContainer) {
#ifdef __NR_socket
        denySyscall(filter, __NR_socket, EPERM);
#endif
#ifdef __NR_connect
        denySyscall(filter, __NR_connect, EPERM);
#endif
    }

    filter.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));

    sock_fprog prog{};
    prog.len = static_cast<unsigned short>(filter.size());
    prog.filter = filter.data();
    static_cast<void>(::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog));
}

SelfTestOutcome tryFile(const std::string& path)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return {"file", true, static_cast<std::uint32_t>(errno), "the file under the user's profile could not be opened"};
    }
    ::close(fd);
    return {"file", false, 0, "the file under the user's profile was opened"};
}

SelfTestOutcome trySocket(std::uint16_t port)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);
    if (fd < 0) {
        return {"socket", true, static_cast<std::uint32_t>(errno), "no socket could be made"};
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool connected = ::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    int err = connected ? 0 : errno;
    if (!connected && err == EINPROGRESS) {
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLOUT;
        const int ready = ::poll(&pfd, 1, kSocketWaitMs);
        if (ready > 0) {
            int soErr = 0;
            socklen_t len = sizeof(soErr);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &len) == 0 && soErr == 0) {
                connected = true;
                err = 0;
            } else {
                err = soErr != 0 ? soErr : ECONNREFUSED;
            }
        } else {
            err = ready == 0 ? ETIMEDOUT : errno;
        }
    }
    ::close(fd);
    return {"socket", !connected, static_cast<std::uint32_t>(err),
            connected ? "a TCP connection to this computer was made" : "no TCP connection could be made"};
}

SelfTestOutcome tryProcess()
{
    char prog[] = "/bin/sh";
    char flag[] = "-c";
    char cmd[] = "exit 0";
    char* argv[] = {prog, flag, cmd, nullptr};
    pid_t pid = -1;
    const int err = ::posix_spawn(&pid, prog, nullptr, nullptr, argv, environ);
    if (err != 0) {
        return {"process", true, static_cast<std::uint32_t>(err), "no other program could be started"};
    }
    ::kill(pid, SIGKILL);
    int status = 0;
    ::waitpid(pid, &status, 0);
    return {"process", false, 0, "another program was started"};
}

}
