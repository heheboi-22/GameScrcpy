// Linux POSIX TCP stream implementation.

#include "gs/platform/TcpStream.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <utility>

namespace gs::platform {

namespace {

int asFd(std::uintptr_t value) noexcept
{
    return static_cast<int>(static_cast<std::intptr_t>(value));
}

std::uintptr_t fromFd(int fd) noexcept
{
    return static_cast<std::uintptr_t>(static_cast<std::intptr_t>(fd));
}

void applyTimeout(int fd, int optname, std::chrono::milliseconds timeout) noexcept
{
    if (fd < 0)
        return;
    timeval tv{};
    if (timeout.count() > 0) {
        tv.tv_sec = static_cast<time_t>(timeout.count() / 1000);
        tv.tv_usec = static_cast<suseconds_t>((timeout.count() % 1000) * 1000);
    }
    ::setsockopt(fd, SOL_SOCKET, optname, &tv, sizeof(tv));
}

}

TcpStream::TcpStream(TcpStream&& other) noexcept
    : m_socket(std::exchange(other.m_socket, kInvalid))
    , m_readTimeout(other.m_readTimeout)
    , m_writeTimeout(other.m_writeTimeout)
    , m_lastRead(other.m_lastRead)
    , m_lastWrite(other.m_lastWrite)
    , m_interrupted(other.m_interrupted.load(std::memory_order_acquire))
{
}

TcpStream& TcpStream::operator=(TcpStream&& other) noexcept
{
    if (this != &other) {
        close();
        m_socket = std::exchange(other.m_socket, kInvalid);
        m_readTimeout = other.m_readTimeout;
        m_writeTimeout = other.m_writeTimeout;
        m_lastRead = other.m_lastRead;
        m_lastWrite = other.m_lastWrite;
        m_interrupted.store(other.m_interrupted.load(std::memory_order_acquire), std::memory_order_release);
    }
    return *this;
}

TcpStream::~TcpStream()
{
    close();
}

void TcpStream::close() noexcept
{
    if (m_socket != kInvalid) {
        ::close(asFd(m_socket));
        m_socket = kInvalid;
    }
}

std::optional<TcpStream> TcpStream::connectLoopback(std::uint16_t port)
{
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
    if (fd < 0)
        return std::nullopt;

    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return std::nullopt;
    }
    return TcpStream(fromFd(fd));
}

void TcpStream::setReadTimeout(std::chrono::milliseconds timeout) noexcept
{
    m_readTimeout = timeout;
    if (m_socket != kInvalid)
        applyTimeout(asFd(m_socket), SO_RCVTIMEO, timeout);
}

void TcpStream::setWriteTimeout(std::chrono::milliseconds timeout) noexcept
{
    m_writeTimeout = timeout;
    if (m_socket != kInvalid)
        applyTimeout(asFd(m_socket), SO_SNDTIMEO, timeout);
}

bool TcpStream::writeAll(std::span<const std::uint8_t> bytes) noexcept
{
    if (m_socket == kInvalid) {
        m_lastWrite = IoStatus::Failed;
        return false;
    }
    const int fd = asFd(m_socket);
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t n = ::send(fd, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (m_interrupted.load(std::memory_order_acquire))
            m_lastWrite = IoStatus::Interrupted;
        else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            m_lastWrite = IoStatus::TimedOut;
        else
            m_lastWrite = IoStatus::Failed;
        return false;
    }
    m_lastWrite = IoStatus::Done;
    return true;
}

bool TcpStream::writeAll(std::string_view text) noexcept
{
    return writeAll(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

bool TcpStream::readExact(std::span<std::uint8_t> bytes) noexcept
{
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const std::size_t got = readSome(bytes.subspan(offset));
        if (got == 0)
            return false;
        offset += got;
    }
    m_lastRead = IoStatus::Done;
    return true;
}

std::size_t TcpStream::readSome(std::span<std::uint8_t> bytes) noexcept
{
    if (bytes.empty()) {
        m_lastRead = IoStatus::Done;
        return 0;
    }
    if (m_socket == kInvalid) {
        m_lastRead = IoStatus::Failed;
        return 0;
    }
    const int fd = asFd(m_socket);
    for (;;) {
        const ssize_t n = ::recv(fd, bytes.data(), bytes.size(), 0);
        if (n > 0) {
            m_lastRead = IoStatus::Done;
            return static_cast<std::size_t>(n);
        }
        if (n == 0) {
            m_lastRead = m_interrupted.load(std::memory_order_acquire) ? IoStatus::Interrupted : IoStatus::Closed;
            return 0;
        }
        if (errno == EINTR)
            continue;
        if (m_interrupted.load(std::memory_order_acquire))
            m_lastRead = IoStatus::Interrupted;
        else if (errno == EAGAIN || errno == EWOULDBLOCK)
            m_lastRead = IoStatus::TimedOut;
        else
            m_lastRead = IoStatus::Failed;
        return 0;
    }
}

void TcpStream::interrupt() noexcept
{
    m_interrupted.store(true, std::memory_order_release);
    if (m_socket != kInvalid)
        ::shutdown(asFd(m_socket), SHUT_RDWR);
}

}
