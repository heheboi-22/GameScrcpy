// Linux POSIX UDP socket implementation with eventfd interrupt wake and MSG_TRUNC filtering.

#include "gs/platform/UdpSocket.h"

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace gs::platform {

struct UdpSocket::VideoFlow {
    Marking state = Marking::None;
    int wakeFd = -1;
    int receiveTimeoutMs = -1;

    VideoFlow() noexcept : wakeFd(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)) {}
    ~VideoFlow()
    {
        if (wakeFd >= 0) {
            ::close(wakeFd);
            wakeFd = -1;
        }
    }
};

namespace {

int asFd(std::uintptr_t value) noexcept
{
    return static_cast<int>(static_cast<std::intptr_t>(value));
}

std::uintptr_t fromFd(int fd) noexcept
{
    return static_cast<std::uintptr_t>(static_cast<std::intptr_t>(fd));
}

void toSockaddr(const UdpEndpoint& ep, sockaddr_storage& storage, socklen_t& len) noexcept
{
    std::memset(&storage, 0, sizeof(storage));
    if (ep.v6) {
        auto* addr = reinterpret_cast<sockaddr_in6*>(&storage);
        addr->sin6_family = AF_INET6;
        addr->sin6_port = htons(ep.port);
        std::memcpy(&addr->sin6_addr, ep.address.data(), 16);
        len = sizeof(sockaddr_in6);
    } else {
        auto* addr = reinterpret_cast<sockaddr_in*>(&storage);
        addr->sin_family = AF_INET;
        addr->sin_port = htons(ep.port);
        std::memcpy(&addr->sin_addr, ep.address.data(), 4);
        len = sizeof(sockaddr_in);
    }
}

UdpEndpoint fromSockaddr(const sockaddr_storage& storage) noexcept
{
    UdpEndpoint ep{};
    if (storage.ss_family == AF_INET6) {
        const auto* addr = reinterpret_cast<const sockaddr_in6*>(&storage);
        ep.v6 = true;
        ep.port = ntohs(addr->sin6_port);
        std::memcpy(ep.address.data(), &addr->sin6_addr, 16);
    } else if (storage.ss_family == AF_INET) {
        const auto* addr = reinterpret_cast<const sockaddr_in*>(&storage);
        ep.v6 = false;
        ep.port = ntohs(addr->sin_port);
        std::memcpy(ep.address.data(), &addr->sin_addr, 4);
    }
    return ep;
}

}

std::optional<UdpEndpoint> UdpEndpoint::parse(std::string_view host, std::uint16_t port)
{
    std::string hostStr(host);
    UdpEndpoint ep{};
    ep.port = port;
    in_addr v4{};
    if (::inet_pton(AF_INET, hostStr.c_str(), &v4) == 1) {
        ep.v6 = false;
        std::memcpy(ep.address.data(), &v4, 4);
        return ep;
    }
    in6_addr v6{};
    if (::inet_pton(AF_INET6, hostStr.c_str(), &v6) == 1) {
        ep.v6 = true;
        std::memcpy(ep.address.data(), &v6, 16);
        return ep;
    }
    return std::nullopt;
}

UdpEndpoint UdpEndpoint::loopback(std::uint16_t port) noexcept
{
    UdpEndpoint ep{};
    ep.address[0] = 127;
    ep.address[3] = 1;
    ep.port = port;
    ep.v6 = false;
    return ep;
}

UdpEndpoint UdpEndpoint::any(bool v6, std::uint16_t port) noexcept
{
    UdpEndpoint ep{};
    ep.port = port;
    ep.v6 = v6;
    return ep;
}

std::string UdpEndpoint::toString() const
{
    char buf[INET6_ADDRSTRLEN]{};
    if (v6) {
        in6_addr addr{};
        std::memcpy(&addr, address.data(), 16);
        ::inet_ntop(AF_INET6, &addr, buf, sizeof(buf));
        return "[" + std::string(buf) + "]:" + std::to_string(port);
    }
    in_addr addr{};
    std::memcpy(&addr, address.data(), 4);
    ::inet_ntop(AF_INET, &addr, buf, sizeof(buf));
    return std::string(buf) + ":" + std::to_string(port);
}

UdpSocket::UdpSocket(UdpSocket&& other) noexcept
    : m_socket(std::exchange(other.m_socket, kInvalid))
    , m_v6(other.m_v6)
    , m_interrupted(other.m_interrupted.load(std::memory_order_acquire))
    , m_receiving(other.m_receiving.load(std::memory_order_acquire))
    , m_receiveTimedOut(other.m_receiveTimedOut)
    , m_videoFlow(std::move(other.m_videoFlow))
{
}

UdpSocket& UdpSocket::operator=(UdpSocket&& other) noexcept
{
    if (this != &other) {
        close();
        m_socket = std::exchange(other.m_socket, kInvalid);
        m_v6 = other.m_v6;
        m_interrupted.store(other.m_interrupted.load(std::memory_order_acquire), std::memory_order_release);
        m_receiving.store(other.m_receiving.load(std::memory_order_acquire), std::memory_order_release);
        m_receiveTimedOut = other.m_receiveTimedOut;
        m_videoFlow = std::move(other.m_videoFlow);
    }
    return *this;
}

UdpSocket::~UdpSocket()
{
    close();
}

void UdpSocket::close() noexcept
{
    if (m_socket != kInvalid) {
        ::close(asFd(m_socket));
        m_socket = kInvalid;
    }
}

std::optional<UdpSocket> UdpSocket::bind(const UdpEndpoint& local)
{
    const int family = local.v6 ? AF_INET6 : AF_INET;
    const int fd = ::socket(family, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
    if (fd < 0) {
        return std::nullopt;
    }

    if (local.v6) {
        int v6only = 1;
        ::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
    }

    sockaddr_storage storage{};
    socklen_t len = 0;
    toSockaddr(local, storage, len);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&storage), len) != 0) {
        ::close(fd);
        return std::nullopt;
    }
    UdpSocket sock(fromFd(fd), local.v6);
    sock.m_videoFlow = std::make_shared<VideoFlow>();
    return sock;
}

std::uint16_t UdpSocket::localPort() const noexcept
{
    if (m_socket == kInvalid) {
        return 0;
    }
    sockaddr_storage storage{};
    socklen_t len = sizeof(storage);
    if (::getsockname(asFd(m_socket), reinterpret_cast<sockaddr*>(&storage), &len) != 0) {
        return 0;
    }
    return fromSockaddr(storage).port;
}

void UdpSocket::setReceiveTimeout(std::chrono::milliseconds timeout) noexcept
{
    if (m_videoFlow) {
        m_videoFlow->receiveTimeoutMs = timeout.count() > 0 ? static_cast<int>(timeout.count()) : -1;
    }
}

bool UdpSocket::setReceiveBufferSize(std::size_t bytes) noexcept
{
    if (m_socket == kInvalid) {
        return false;
    }
    const int value = static_cast<int>(bytes);
    return ::setsockopt(asFd(m_socket), SOL_SOCKET, SO_RCVBUF, &value, sizeof(value)) == 0;
}

bool UdpSocket::markAsVideo(const UdpEndpoint& to) noexcept
{
    if (m_socket == kInvalid || to.v6 != m_v6 || to.port == 0) {
        return false;
    }
    if (!m_videoFlow) {
        m_videoFlow = std::make_shared<VideoFlow>();
    }
    if (m_videoFlow->state != Marking::None) {
        return false;
    }
    // DSCP AF41 (0x22 << 2 = 0x88) for interactive video streaming.
    const int dscp = 0x88;
    const int level = m_v6 ? IPPROTO_IPV6 : IPPROTO_IP;
    const int opt = m_v6 ? IPV6_TCLASS : IP_TOS;
    const bool ok = ::setsockopt(asFd(m_socket), level, opt, &dscp, sizeof(dscp)) == 0;
    m_videoFlow->state = ok ? Marking::Video : Marking::Failed;
    return ok;
}

UdpSocket::Marking UdpSocket::marking() const noexcept
{
    return m_videoFlow ? m_videoFlow->state : Marking::None;
}

UdpSocket::Marking UdpSocket::waitForMarking(std::chrono::milliseconds /*timeout*/) const
{
    return marking();
}

bool UdpSocket::sendTo(const UdpEndpoint& to, std::span<const std::uint8_t> datagram) noexcept
{
    if (m_socket == kInvalid || m_interrupted.load(std::memory_order_acquire) || to.v6 != m_v6) {
        return false;
    }
    sockaddr_storage storage{};
    socklen_t len = 0;
    toSockaddr(to, storage, len);
    const ssize_t n = ::sendto(asFd(m_socket), datagram.data(), datagram.size(), MSG_NOSIGNAL,
                               reinterpret_cast<const sockaddr*>(&storage), len);
    return n == static_cast<ssize_t>(datagram.size());
}

std::optional<UdpSocket::Received> UdpSocket::receive(std::span<std::uint8_t> buffer) noexcept
{
    m_receiveTimedOut = false;
    if (m_socket == kInvalid || m_interrupted.load(std::memory_order_acquire)) {
        return std::nullopt;
    }

    m_receiving.store(true, std::memory_order_release);
    struct Guard {
        std::atomic<bool>& flag;
        ~Guard() { flag.store(false, std::memory_order_release); }
    } guard{m_receiving};

    const int wakeFd = m_videoFlow ? m_videoFlow->wakeFd : -1;
    const int totalTimeoutMs = m_videoFlow ? m_videoFlow->receiveTimeoutMs : -1;
    const auto start = std::chrono::steady_clock::now();

    for (;;) {
        if (m_interrupted.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        int remainingMs = -1;
        if (totalTimeoutMs >= 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            remainingMs = static_cast<int>(std::max<long long>(0, totalTimeoutMs - elapsed));
        }

        pollfd fds[2]{};
        fds[0].fd = asFd(m_socket);
        fds[0].events = POLLIN;
        fds[1].fd = wakeFd;
        fds[1].events = POLLIN;
        const nfds_t nfds = wakeFd >= 0 ? 2 : 1;

        const int ready = ::poll(fds, nfds, remainingMs);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return std::nullopt;
        }
        if (ready == 0) {
            m_receiveTimedOut = true;
            return std::nullopt;
        }
        if ((nfds == 2 && (fds[1].revents & POLLIN)) || m_interrupted.load(std::memory_order_acquire)) {
            return std::nullopt;
        }
        if (fds[0].revents & (POLLERR | POLLNVAL | POLLHUP)) {
            return std::nullopt;
        }
        if (fds[0].revents & POLLIN) {
            sockaddr_storage storage{};
            socklen_t len = sizeof(storage);
            const ssize_t n = ::recvfrom(asFd(m_socket), buffer.data(), buffer.size(), MSG_TRUNC | MSG_DONTWAIT,
                                         reinterpret_cast<sockaddr*>(&storage), &len);
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                return std::nullopt;
            }
            if (static_cast<std::size_t>(n) > buffer.size()) {
                // Drop datagrams larger than the caller's buffer (matches Winsock WSAEMSGSIZE drop).
                continue;
            }
            return Received{static_cast<std::size_t>(n), fromSockaddr(storage)};
        }
    }
}

void UdpSocket::interrupt() noexcept
{
    m_interrupted.store(true, std::memory_order_release);
    if (m_videoFlow && m_videoFlow->wakeFd >= 0) {
        const std::uint64_t one = 1;
        const ssize_t ignored = ::write(m_videoFlow->wakeFd, &one, sizeof(one));
        (void)ignored;
    }
}

}
