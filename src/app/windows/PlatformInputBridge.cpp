// Windows no-op bridge: Raw Input and ClipCursor are handled in gs::platform.

#include "PlatformInputBridge.h"

namespace gs::app {

struct PlatformInputBridge::Impl {
};

PlatformInputBridge::PlatformInputBridge(platform::InputCapture& /*capture*/) = default;
PlatformInputBridge::~PlatformInputBridge() = default;

void PlatformInputBridge::setCaptureTarget(std::uintptr_t /*window*/)
{
}

void PlatformInputBridge::setPointerLocked(bool /*locked*/)
{
}

}
