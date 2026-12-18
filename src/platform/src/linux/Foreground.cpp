// Linux foreground window and input state queries.

#include "gs/platform/Foreground.h"

namespace gs::platform {

struct ForegroundWatcher::Impl {
    Changed changed;
};

bool isInFront(std::uintptr_t /*window*/) noexcept
{
    return true;
}

std::uint8_t pressedMouseButtons() noexcept
{
    return 0;
}

bool scanCodeHeld(std::uint16_t /*scanCode*/) noexcept
{
    return false;
}

ForegroundWatcher::ForegroundWatcher(Changed changed)
    : m_impl(std::make_unique<Impl>(Impl{std::move(changed)}))
{
}

ForegroundWatcher::~ForegroundWatcher() = default;

bool ForegroundWatcher::started() const noexcept
{
    return m_impl != nullptr;
}

}
