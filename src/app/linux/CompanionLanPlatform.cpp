// Linux implementation of CompanionLan POSIX sockets, default route lookup, and mDNS announcer fallback.
#include "CompanionLanPlatform.h"

#include <gs/base/Log.h>

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <fstream>
#include <sstream>
#include <string>

namespace gs::app {

namespace {

using namespace std::chrono_literals;

constexpr std::string_view kLog = "companion";
constexpr std::chrono::milliseconds kDrainTimeout = 2s;

timeval toTimeval(std::chrono::milliseconds timeout) noexcept
{
    const auto clamped = std::max<std::chrono::milliseconds::rep>(timeout.count(), 0);
    timeval tv{};
    tv.tv_sec = static_cast<time_t>(clamped / 1000);
    tv.tv_usec = static_cast<suseconds_t>((clamped % 1000) * 1000);
    return tv;
}

class LinuxAnnouncer final : public LanAnnouncer
{
public:
    std::string problem() override
    {
        return "mDNS announcement is not enabled on Linux, so the phone finds this computer by its IP address";
    }

    void announce(const std::set<std::string>&, std::uint16_t) override {}
};

}

LanSocket::LanSocket(std::uintptr_t handle) noexcept
    : m_handle(handle)
{
    const int noDelay = 1;
    setsockopt(static_cast<int>(m_handle), IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay));
}

LanSocket::~LanSocket()
{
    ::close(static_cast<int>(m_handle));
}

void LanSocket::setTimeouts(std::chrono::milliseconds read, std::chrono::milliseconds write) noexcept
{
    const timeval readTv = toTimeval(read);
    const timeval writeTv = toTimeval(write);
    setsockopt(static_cast<int>(m_handle), SOL_SOCKET, SO_RCVTIMEO, &readTv, sizeof(readTv));
    setsockopt(static_cast<int>(m_handle), SOL_SOCKET, SO_SNDTIMEO, &writeTv, sizeof(writeTv));
}

bool LanSocket::writeAll(std::span<const std::uint8_t> bytes) noexcept
{
    while (!bytes.empty()) {
        const ssize_t sent = ::send(static_cast<int>(m_handle), bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (sent <= 0) {
            if (sent < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
        bytes = bytes.subspan(static_cast<std::size_t>(sent));
    }
    return true;
}

std::size_t LanSocket::readSome(std::span<std::uint8_t> bytes) noexcept
{
    for (;;) {
        const ssize_t received = ::recv(static_cast<int>(m_handle), bytes.data(), bytes.size(), 0);
        if (received < 0 && errno == EINTR) {
            continue;
        }
        m_timedOut = received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
        return received > 0 ? static_cast<std::size_t>(received) : 0;
    }
}

bool LanSocket::readExact(std::span<std::uint8_t> bytes) noexcept
{
    while (!bytes.empty()) {
        const std::size_t received = readSome(bytes);
        if (received == 0) {
            return false;
        }
        bytes = bytes.subspan(received);
    }
    return true;
}

void LanSocket::interrupt() noexcept
{
    ::shutdown(static_cast<int>(m_handle), SHUT_RDWR);
}

void LanSocket::finish() noexcept
{
    ::shutdown(static_cast<int>(m_handle), SHUT_WR);
    setTimeouts(kDrainTimeout, kDrainTimeout);
    std::array<std::uint8_t, 512> scratch{};
    while (readSome(scratch) > 0) {
    }
}

LanListenerResult openLanListener(std::uint16_t port, bool loopbackOnly, int backlog) noexcept
{
    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    if (listener < 0) {
        return {};
    }
    const int reuse = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(loopbackOnly ? INADDR_LOOPBACK : INADDR_ANY);
    address.sin_port = htons(port);
    bool bound = ::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    if (!bound && port != 0) {
        address.sin_port = 0;
        bound = ::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    }
    if (!bound || ::listen(listener, backlog) != 0) {
        log::warning(kLog, "the companion cannot listen on the local network (errno {})", errno);
        ::close(listener);
        return {};
    }
    socklen_t size = sizeof(address);
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
    return {.handle = static_cast<std::uintptr_t>(listener), .port = ntohs(address.sin_port)};
}

void closeLanListener(std::uintptr_t handle) noexcept
{
    if (handle != kInvalidLanSocket) {
        const int fd = static_cast<int>(handle);
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
}

LanAcceptResult acceptLanClient(std::uintptr_t listener, bool closing) noexcept
{
    const int client = ::accept4(static_cast<int>(listener), nullptr, nullptr, SOCK_CLOEXEC);
    if (client < 0) {
        const int error = errno;
        const bool fatal = closing || error == EBADF || error == EINVAL || error == EINTR;
        return {.client = kInvalidLanSocket, .fatal = fatal};
    }
    return {.client = static_cast<std::uintptr_t>(client), .fatal = false};
}

std::uint32_t defaultRouteInterface() noexcept
{
    std::ifstream route("/proc/net/route");
    std::string line;
    std::getline(route, line);
    while (std::getline(route, line)) {
        std::istringstream row(line);
        std::string iface;
        std::string destination;
        if ((row >> iface >> destination) && destination == "00000000") {
            return static_cast<std::uint32_t>(if_nametoindex(iface.c_str()));
        }
    }
    return 0;
}

std::unique_ptr<LanAnnouncer> makeLanAnnouncer()
{
    return std::make_unique<LinuxAnnouncer>();
}

}
