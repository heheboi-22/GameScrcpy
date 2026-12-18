#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace gs::exthost::detail {

using IpcHandle = std::intptr_t;
inline constexpr IpcHandle kInvalidHandle = -1;

[[nodiscard]] constexpr bool validHandle(IpcHandle handle) noexcept
{
    return handle != kInvalidHandle;
}

class DynamicLibrary
{
public:
    DynamicLibrary() = default;
    ~DynamicLibrary();
    DynamicLibrary(DynamicLibrary&& other) noexcept;
    DynamicLibrary& operator=(DynamicLibrary&& other) noexcept;
    DynamicLibrary(const DynamicLibrary&) = delete;
    DynamicLibrary& operator=(const DynamicLibrary&) = delete;

    [[nodiscard]] static std::optional<DynamicLibrary> open(const std::filesystem::path& path, std::string& problem);
    [[nodiscard]] static bool isLoaded(const std::filesystem::path& path);

    [[nodiscard]] bool valid() const noexcept { return m_handle != nullptr; }
    [[nodiscard]] void* symbol(const char* name) const noexcept;
    void close() noexcept;

private:
    explicit DynamicLibrary(void* handle) noexcept
        : m_handle(handle)
    {
    }

    void* m_handle = nullptr;
};

[[nodiscard]] bool createSharedMemory(std::size_t bytes, IpcHandle& outHandle, void*& outView) noexcept;
[[nodiscard]] bool openSharedMemory(IpcHandle handle, std::size_t bytes, bool readOnly, void*& outView) noexcept;
void closeSharedMemory(IpcHandle& handle, void*& view, std::size_t bytes) noexcept;
void closeHandle(IpcHandle& handle) noexcept;

[[nodiscard]] IpcHandle createWakeEvent() noexcept;
void signalWakeEvent(IpcHandle handle) noexcept;
void closeWakeEvent(IpcHandle& handle) noexcept;
[[nodiscard]] bool waitWakeEvent(IpcHandle handle, std::chrono::milliseconds timeout) noexcept;
[[nodiscard]] bool waitWakeEventOrStop(IpcHandle handle, const std::stop_token& stop) noexcept;

struct WaitTarget {
    IpcHandle handle = kInvalidHandle;
    bool autoReset = true;
};

enum class WaitOutcome : std::uint8_t { First, Second, Third, Timeout, Error };

[[nodiscard]] WaitOutcome waitAny(std::span<const WaitTarget> targets,
                                  std::optional<std::chrono::milliseconds> timeout) noexcept;

struct HandleBridge {
    IpcHandle localSocket = kInvalidHandle;
    IpcHandle childSocket = kInvalidHandle;
    bool isParent = false;
    std::uint64_t nextToken = 0;

    [[nodiscard]] static bool createPair(HandleBridge& out) noexcept;
    [[nodiscard]] static HandleBridge adoptChild(IpcHandle childSocket) noexcept;
    void closeChildEndpoint() noexcept;
    void close() noexcept;

    [[nodiscard]] bool sendHandle(IpcHandle peerProcess, IpcHandle localHandle, bool readOnly,
                                  std::uint64_t& outToken) noexcept;
    [[nodiscard]] IpcHandle receiveHandle(IpcHandle peerProcess, std::uint64_t token) noexcept;
    void discardSentHandle(IpcHandle peerProcess, std::uint64_t token) noexcept;
};

}
