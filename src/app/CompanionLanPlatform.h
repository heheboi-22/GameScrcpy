// Platform abstraction for CompanionLan sockets, default route lookup, and mDNS announcements.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <string>

namespace gs::app {

inline constexpr std::uintptr_t kInvalidLanSocket = ~std::uintptr_t{0};

class LanSocket final
{
public:
    explicit LanSocket(std::uintptr_t handle) noexcept;
    ~LanSocket();
    LanSocket(const LanSocket&) = delete;
    LanSocket& operator=(const LanSocket&) = delete;

    void setTimeouts(std::chrono::milliseconds read, std::chrono::milliseconds write) noexcept;
    [[nodiscard]] bool writeAll(std::span<const std::uint8_t> bytes) noexcept;
    [[nodiscard]] std::size_t readSome(std::span<std::uint8_t> bytes) noexcept;
    [[nodiscard]] bool readExact(std::span<std::uint8_t> bytes) noexcept;
    [[nodiscard]] bool timedOut() const noexcept { return m_timedOut.load(); }
    void interrupt() noexcept;
    void finish() noexcept;

private:
    std::uintptr_t m_handle;
    std::atomic<bool> m_timedOut{false};
};

struct LanListenerResult {
    std::uintptr_t handle = kInvalidLanSocket;
    std::uint16_t port = 0;
};

struct LanAcceptResult {
    std::uintptr_t client = kInvalidLanSocket;
    bool fatal = false;
};

[[nodiscard]] LanListenerResult openLanListener(std::uint16_t port, bool loopbackOnly, int backlog) noexcept;
void closeLanListener(std::uintptr_t handle) noexcept;
[[nodiscard]] LanAcceptResult acceptLanClient(std::uintptr_t listener, bool closing) noexcept;
[[nodiscard]] std::uint32_t defaultRouteInterface() noexcept;

class LanAnnouncer
{
public:
    virtual ~LanAnnouncer() = default;
    [[nodiscard]] virtual std::string problem() = 0;
    virtual void announce(const std::set<std::string>& names, std::uint16_t port) = 0;
};

[[nodiscard]] std::unique_ptr<LanAnnouncer> makeLanAnnouncer();

}
