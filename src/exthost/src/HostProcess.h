#pragma once

#include "Channel.h"
#include "OsIpc.h"
#include "gs/exthost/Hosted.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace gs::exthost::detail {

inline constexpr std::uint32_t kStoppedExit = 9;

class HostProcess
{
public:
    HostProcess() = default;
    ~HostProcess();
    HostProcess(HostProcess&& other) noexcept;
    HostProcess& operator=(HostProcess&& other) noexcept;
    HostProcess(const HostProcess&) = delete;
    HostProcess& operator=(const HostProcess&) = delete;

    [[nodiscard]] static std::optional<HostProcess> launch(const HostedOptions& options, Channel& channel,
                                                           std::string& problem);

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] IpcHandle waitHandle() const noexcept;
    [[nodiscard]] IpcHandle peerHandle() const noexcept;
    void terminate() noexcept;
    [[nodiscard]] bool waitForExit(std::chrono::milliseconds timeout) noexcept;
    [[nodiscard]] std::uint32_t exitCode() noexcept;
    void close() noexcept;

    [[nodiscard]] static bool isSessionEndExit(std::uint32_t code) noexcept;

private:
    struct Impl;
    explicit HostProcess(Impl* impl) noexcept;

    Impl* m_impl = nullptr;
};

class ParentWatch
{
public:
    ParentWatch() = default;
    ~ParentWatch();
    ParentWatch(ParentWatch&& other) noexcept;
    ParentWatch& operator=(ParentWatch&& other) noexcept;
    ParentWatch(const ParentWatch&) = delete;
    ParentWatch& operator=(const ParentWatch&) = delete;

    [[nodiscard]] static ParentWatch open(std::uint64_t parentId) noexcept;

    [[nodiscard]] bool valid() const noexcept { return validHandle(m_handle); }
    [[nodiscard]] IpcHandle waitHandle() const noexcept { return m_handle; }
    void close() noexcept;

private:
    explicit ParentWatch(IpcHandle handle) noexcept
        : m_handle(handle)
    {
    }

    IpcHandle m_handle = kInvalidHandle;
};

void prepareServerProcess() noexcept;

}
