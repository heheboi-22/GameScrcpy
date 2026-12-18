#include "OsIpc.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <utility>

namespace gs::exthost::detail {

namespace {

int toFd(IpcHandle handle) noexcept
{
    return validHandle(handle) ? static_cast<int>(handle) : -1;
}

void drainEventFd(int fd) noexcept
{
    std::uint64_t value = 0;
    while (::read(fd, &value, sizeof(value)) < 0 && errno == EINTR) {
    }
}

}

DynamicLibrary::~DynamicLibrary()
{
    close();
}

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept
    : m_handle(std::exchange(other.m_handle, nullptr))
{
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept
{
    if (this != &other) {
        close();
        m_handle = std::exchange(other.m_handle, nullptr);
    }
    return *this;
}

std::optional<DynamicLibrary> DynamicLibrary::open(const std::filesystem::path& path, std::string& problem)
{
    void* handle = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* err = ::dlerror();
        problem = std::string("could not load the shared library: ") + (err != nullptr ? err : "unknown error");
        return std::nullopt;
    }
    return DynamicLibrary(handle);
}

bool DynamicLibrary::isLoaded(const std::filesystem::path& path)
{
    std::error_code error;
    const std::filesystem::path full = std::filesystem::absolute(path, error);
    if (error) {
        return false;
    }
    void* handle = ::dlopen(full.c_str(), RTLD_NOLOAD | RTLD_LAZY);
    if (handle != nullptr) {
        ::dlclose(handle);
        return true;
    }
    return false;
}

void* DynamicLibrary::symbol(const char* name) const noexcept
{
    if (m_handle == nullptr || name == nullptr) {
        return nullptr;
    }
    return ::dlsym(m_handle, name);
}

void DynamicLibrary::close() noexcept
{
    if (m_handle != nullptr) {
        ::dlclose(m_handle);
        m_handle = nullptr;
    }
}

bool createSharedMemory(std::size_t bytes, IpcHandle& outHandle, void*& outView) noexcept
{
    outHandle = kInvalidHandle;
    outView = nullptr;
    if (bytes == 0) {
        return false;
    }
    const int fd = ::memfd_create("gs-exthost", MFD_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    while (::ftruncate(fd, static_cast<off_t>(bytes)) < 0) {
        if (errno != EINTR) {
            ::close(fd);
            return false;
        }
    }
    void* view = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        ::close(fd);
        return false;
    }
    outHandle = fd;
    outView = view;
    return true;
}

bool openSharedMemory(IpcHandle handle, std::size_t bytes, bool readOnly, void*& outView) noexcept
{
    outView = nullptr;
    const int fd = toFd(handle);
    if (fd < 0 || bytes == 0) {
        return false;
    }
    const int prot = readOnly ? PROT_READ : (PROT_READ | PROT_WRITE);
    void* view = ::mmap(nullptr, bytes, prot, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        return false;
    }
    outView = view;
    return true;
}

void closeSharedMemory(IpcHandle& handle, void*& view, std::size_t bytes) noexcept
{
    if (view != nullptr && bytes > 0) {
        ::munmap(view, bytes);
        view = nullptr;
    }
    closeHandle(handle);
}

void closeHandle(IpcHandle& handle) noexcept
{
    if (validHandle(handle)) {
        ::close(toFd(handle));
        handle = kInvalidHandle;
    }
}

IpcHandle createWakeEvent() noexcept
{
    const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    return fd >= 0 ? static_cast<IpcHandle>(fd) : kInvalidHandle;
}

void signalWakeEvent(IpcHandle handle) noexcept
{
    const int fd = toFd(handle);
    if (fd < 0) {
        return;
    }
    const std::uint64_t one = 1;
    while (::write(fd, &one, sizeof(one)) < 0 && errno == EINTR) {
    }
}

void closeWakeEvent(IpcHandle& handle) noexcept
{
    closeHandle(handle);
}

bool waitWakeEvent(IpcHandle handle, std::chrono::milliseconds timeout) noexcept
{
    const int fd = toFd(handle);
    if (fd < 0) {
        return false;
    }
    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLIN;
    const int ms = static_cast<int>(std::max<std::int64_t>(timeout.count(), 0));
    for (;;) {
        const int rc = ::poll(&pfd, 1, ms);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (rc == 0) {
            return false;
        }
        if ((pfd.revents & POLLIN) != 0) {
            drainEventFd(fd);
            return true;
        }
        return false;
    }
}

bool waitWakeEventOrStop(IpcHandle handle, const std::stop_token& stop) noexcept
{
    const int fd = toFd(handle);
    if (fd < 0 || stop.stop_requested()) {
        return false;
    }
    const int stopFd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (stopFd < 0) {
        return false;
    }
    const std::stop_callback onStop(stop, [stopFd] {
        const std::uint64_t one = 1;
        while (::write(stopFd, &one, sizeof(one)) < 0 && errno == EINTR) {
        }
    });
    if (stop.stop_requested()) {
        ::close(stopFd);
        return false;
    }
    std::array<pollfd, 2> pfds{};
    pfds[0] = pollfd{.fd = fd, .events = POLLIN, .revents = 0};
    pfds[1] = pollfd{.fd = stopFd, .events = POLLIN, .revents = 0};
    bool signaled = false;
    for (;;) {
        const int rc = ::poll(pfds.data(), pfds.size(), -1);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if ((pfds[1].revents & POLLIN) != 0 || stop.stop_requested()) {
            break;
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            drainEventFd(fd);
            signaled = true;
            break;
        }
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            break;
        }
    }
    ::close(stopFd);
    return signaled && !stop.stop_requested();
}

WaitOutcome waitAny(std::span<const WaitTarget> targets, std::optional<std::chrono::milliseconds> timeout) noexcept
{
    std::array<pollfd, 3> pfds{};
    std::array<bool, 3> autoReset{};
    std::size_t count = 0;
    for (const WaitTarget& target : targets) {
        if (count >= pfds.size()) {
            break;
        }
        const int fd = toFd(target.handle);
        if (fd >= 0) {
            pfds[count] = pollfd{.fd = fd, .events = POLLIN, .revents = 0};
            autoReset[count] = target.autoReset;
            ++count;
        }
    }
    if (count == 0) {
        return WaitOutcome::Error;
    }
    const int ms = timeout ? static_cast<int>(std::max<std::int64_t>(timeout->count(), 0)) : -1;
    for (;;) {
        const int rc = ::poll(pfds.data(), static_cast<nfds_t>(count), ms);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return WaitOutcome::Error;
        }
        if (rc == 0) {
            return WaitOutcome::Timeout;
        }
        for (std::size_t i = 0; i < count; ++i) {
            if ((pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                if (autoReset[i] && (pfds[i].revents & POLLIN) != 0) {
                    drainEventFd(pfds[i].fd);
                }
                if (i == 0) {
                    return WaitOutcome::First;
                }
                if (i == 1) {
                    return WaitOutcome::Second;
                }
                return WaitOutcome::Third;
            }
        }
        return WaitOutcome::Error;
    }
}

bool HandleBridge::createPair(HandleBridge& out) noexcept
{
    out = HandleBridge{};
    int fds[2] = {-1, -1};
    if (::socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, fds) != 0) {
        return false;
    }
    out.localSocket = fds[0];
    out.childSocket = fds[1];
    out.isParent = true;
    return true;
}

HandleBridge HandleBridge::adoptChild(IpcHandle childFd) noexcept
{
    HandleBridge bridge{};
    bridge.localSocket = childFd;
    bridge.childSocket = kInvalidHandle;
    bridge.isParent = false;
    return bridge;
}

void HandleBridge::closeChildEndpoint() noexcept
{
    closeHandle(childSocket);
}

void HandleBridge::close() noexcept
{
    closeHandle(localSocket);
    closeHandle(childSocket);
}

bool HandleBridge::sendHandle(IpcHandle, IpcHandle localHandle, bool, std::uint64_t& outToken) noexcept
{
    outToken = 0;
    if (!validHandle(localHandle)) {
        return true;
    }
    const int sock = toFd(localSocket);
    const int fd = toFd(localHandle);
    if (sock < 0 || fd < 0) {
        return false;
    }
    const std::uint64_t token = ++nextToken;
    iovec iov{};
    iov.iov_base = const_cast<std::uint64_t*>(&token);
    iov.iov_len = sizeof(token);

    alignas(cmsghdr) std::byte control[CMSG_SPACE(sizeof(int))]{};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);

    cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(cmsg), &fd, sizeof(fd));

    ssize_t sent = 0;
    do {
        sent = ::sendmsg(sock, &msg, MSG_NOSIGNAL);
    } while (sent < 0 && errno == EINTR);
    if (sent != static_cast<ssize_t>(sizeof(token))) {
        return false;
    }
    outToken = token;
    return true;
}

IpcHandle HandleBridge::receiveHandle(IpcHandle, std::uint64_t token) noexcept
{
    if (token == 0) {
        return kInvalidHandle;
    }
    const int sock = toFd(localSocket);
    if (sock < 0) {
        return kInvalidHandle;
    }
    std::uint64_t receivedToken = 0;
    iovec iov{};
    iov.iov_base = &receivedToken;
    iov.iov_len = sizeof(receivedToken);

    alignas(cmsghdr) std::byte control[CMSG_SPACE(sizeof(int))]{};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof(control);

    ssize_t got = 0;
    do {
        got = ::recvmsg(sock, &msg, MSG_CMSG_CLOEXEC);
    } while (got < 0 && errno == EINTR);
    if (got != static_cast<ssize_t>(sizeof(receivedToken))) {
        return kInvalidHandle;
    }
    int receivedFd = -1;
    for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
            cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
            std::memcpy(&receivedFd, CMSG_DATA(cmsg), sizeof(receivedFd));
            break;
        }
    }
    if (receivedFd < 0 || receivedToken != token) {
        if (receivedFd >= 0) {
            ::close(receivedFd);
        }
        return kInvalidHandle;
    }
    return static_cast<IpcHandle>(receivedFd);
}

void HandleBridge::discardSentHandle(IpcHandle, std::uint64_t) noexcept
{
}

}
