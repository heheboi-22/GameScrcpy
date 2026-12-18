// Platform-specific Qt/compositor input capture and pointer lock bridge.

#pragma once

#include <cstdint>
#include <memory>

namespace gs::platform {
class InputCapture;
}

namespace gs::app {

class PlatformInputBridge final
{
public:
    explicit PlatformInputBridge(platform::InputCapture& capture);
    ~PlatformInputBridge();
    PlatformInputBridge(const PlatformInputBridge&) = delete;
    PlatformInputBridge& operator=(const PlatformInputBridge&) = delete;

    void setCaptureTarget(std::uintptr_t window);
    void setPointerLocked(bool locked);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}
