#pragma once

#include "OsIpc.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gs::exthost::detail {

inline constexpr std::size_t kRingBytes = std::size_t{1} << 20;
inline constexpr std::size_t kMostPayloadBytes = 256 * 1024;

enum class Kind : std::uint32_t {
    Start = 1,
    Ready,
    Failed,
    Call,
    Answer,
    TouchOpen,
    TouchFrame,
    TouchKey,
    TouchClose,
    TouchLost,
    Log,
    Notify,
    Stop,
    TouchText,
    TouchMouse,
    TouchPad,
    InstanceOpen,
    InstanceCall,
    InstanceAnswer,
    InstanceReset,
    InstanceClose,
    JobStart,
    JobCancel,
    JobUpdate,
    JobDone,
    Event,
    Settings,
    DeviceList,
    DeviceAct,
    DevicesChanged,
    Claim,
    ClaimAnswer,
    Release,
    ClaimWanted,
    Subscribe,
    AppEvent,
    InputEvent,
    ServiceCall,
    ServiceAnswer,
    TransportDiscover,
    TransportChanged,
    StreamOpen,
    StreamOpened,
    StreamSend,
    StreamSent,
    StreamData,
    StreamTaken,
    StreamClose,
    StreamClosed,
    SourceList,
    SourceOpen,
    SourceClose,
    MediaRing,
    StreamEnded,
    SourcesChanged,
    SinkOpen,
    SinkClose,
    ExportStart,
    TapOpen,
    TapFrame,
    TapClose,
    TapOverlay,
    TapFailed,
    VisionRun,
    StoreCall,
    StoreAnswer,
    DeviceCall,
    DeviceAnswer,
    DeviceEvent,
};

struct Message {
    Kind kind = Kind::Stop;
    std::uint64_t id = 0;
    std::string payload;
};

enum class ReadResult : std::uint8_t { Read, Empty, Broken };

inline constexpr std::size_t kRingLine = 64;

struct RingHeader {
    alignas(kRingLine) std::atomic<std::uint64_t> head{0};
    std::byte headGap[kRingLine - sizeof(std::atomic<std::uint64_t>)]{};
    alignas(kRingLine) std::atomic<std::uint64_t> tail{0};
    std::byte tailGap[kRingLine - sizeof(std::atomic<std::uint64_t>)]{};
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

class Ring
{
public:
    Ring() = default;
    Ring(RingHeader* header, std::byte* data) noexcept
        : m_header(header)
        , m_data(data)
    {
    }

    [[nodiscard]] bool write(Kind kind, std::uint64_t id, std::string_view payload);
    [[nodiscard]] bool hasRoomFor(std::string_view payload) const noexcept;
    [[nodiscard]] ReadResult read(Message& out);

private:
    void copyIn(std::uint64_t position, const void* source, std::size_t size);
    void copyOut(std::uint64_t position, void* target, std::size_t size) const;

    RingHeader* m_header = nullptr;
    std::byte* m_data = nullptr;
};

class Channel
{
public:
    Channel() = default;
    ~Channel();
    Channel(Channel&& other) noexcept;
    Channel& operator=(Channel&& other) noexcept;
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;

    [[nodiscard]] static std::optional<Channel> create();
    [[nodiscard]] static std::optional<Channel> open(std::string_view handles);

    [[nodiscard]] std::vector<IpcHandle> childHandles() const;
    void closeChildEndpoints() noexcept { m_bridge.closeChildEndpoint(); }

    [[nodiscard]] Ring& toHost() noexcept { return m_toHost; }
    [[nodiscard]] Ring& toApp() noexcept { return m_toApp; }
    [[nodiscard]] IpcHandle toHostEvent() const noexcept { return m_toHostEvent; }
    [[nodiscard]] IpcHandle toAppEvent() const noexcept { return m_toAppEvent; }

    [[nodiscard]] bool sendHandle(IpcHandle peerProcess, IpcHandle localHandle, bool readOnly,
                                  std::uint64_t& outToken) noexcept
    {
        return m_bridge.sendHandle(peerProcess, localHandle, readOnly, outToken);
    }

    [[nodiscard]] IpcHandle receiveHandle(IpcHandle peerProcess, std::uint64_t token) noexcept
    {
        return m_bridge.receiveHandle(peerProcess, token);
    }

    void discardSentHandle(IpcHandle peerProcess, std::uint64_t token) noexcept
    {
        m_bridge.discardSentHandle(peerProcess, token);
    }

private:
    void close() noexcept;
    [[nodiscard]] bool map(bool fresh);

    IpcHandle m_mapping = kInvalidHandle;
    IpcHandle m_toHostEvent = kInvalidHandle;
    IpcHandle m_toAppEvent = kInvalidHandle;
    HandleBridge m_bridge;
    void* m_view = nullptr;
    Ring m_toHost;
    Ring m_toApp;
};

[[nodiscard]] std::string formatHandles(std::span<const IpcHandle> handles);

}
