// Linux streaming power session tracker and system power target.

#include "gs/platform/StreamingPower.h"

#include "gs/base/Log.h"

#include <atomic>
#include <string_view>

namespace gs::platform {

namespace {

constexpr std::string_view kLog = "power";

}

void StreamingPower::begin(std::string_view session, StreamingLink link) noexcept
{
    GS_ASSERT_ON_THREAD(m_thread);
    if (const auto found = m_sessions.find(session); found != m_sessions.end()) {
        if (found->second != link) {
            found->second = link;
            refresh();
        }
        return;
    }
    if (m_sessions.size() >= kMaxSessions) {
        return;
    }
    try {
        m_sessions.emplace(std::string(session), link);
    } catch (...) {
        return;
    }
    refresh();
}

void StreamingPower::end(std::string_view session) noexcept
{
    GS_ASSERT_ON_THREAD(m_thread);
    const auto found = m_sessions.find(session);
    if (found == m_sessions.end()) {
        return;
    }
    m_sessions.erase(found);
    refresh();
}

std::uint32_t StreamingPower::streamingSessions() const noexcept
{
    return static_cast<std::uint32_t>(m_sessions.size());
}

std::uint32_t StreamingPower::wirelessSessions() const noexcept
{
    std::uint32_t count = 0;
    for (const auto& entry : m_sessions) {
        if (entry.second == StreamingLink::Wireless) {
            ++count;
        }
    }
    return count;
}

void StreamingPower::refresh() noexcept
{
    const bool wireless = wirelessSessions() > 0;
    if (wireless != m_mediaStreaming) {
        m_mediaStreaming = wireless;
        const std::uint32_t code = m_target.setMediaStreaming(wireless);
        if (code == 0) {
            log::debug(kLog, "media streaming mode {} requested", wireless ? "on" : "off");
        } else if (!m_mediaReported) {
            m_mediaReported = true;
            log::debug(kLog, "media streaming mode {} failed: {}", wireless ? "on" : "off", code);
        }
    }
    const bool speed = !m_sessions.empty();
    if (speed != m_executionSpeed) {
        m_executionSpeed = speed;
        const std::uint32_t code = m_target.setExecutionSpeed(speed);
        if (code == 0) {
            log::debug(kLog, "process power {}", speed ? "kept out of low-power mode" : "left to the system");
        } else if (!m_speedReported) {
            m_speedReported = true;
            log::debug(kLog, "execution speed {} failed: {}", speed ? "on" : "off", code);
        }
    }
}

struct SystemStreamingPower::Worker {
    std::atomic<std::uint64_t> applied{0};
};

SystemStreamingPower::SystemStreamingPower() noexcept = default;

SystemStreamingPower::~SystemStreamingPower() = default;

std::uint32_t SystemStreamingPower::setMediaStreaming(bool on) noexcept
{
    if (m_worker == nullptr) {
        if (!on) {
            return 0;
        }
        try {
            m_worker = std::make_unique<Worker>();
        } catch (...) {
            return 1;
        }
    }
    m_worker->applied.fetch_add(1, std::memory_order_release);
    return 0;
}

std::uint32_t SystemStreamingPower::setExecutionSpeed(bool /*on*/) noexcept
{
    return 0;
}

std::uint64_t SystemStreamingPower::mediaStreamingApplied() const noexcept
{
    return m_worker == nullptr ? 0 : m_worker->applied.load(std::memory_order_acquire);
}

}
