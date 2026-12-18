// Linux accessibility preferences.

#include "gs/platform/Accessibility.h"

namespace gs::platform {

bool systemAnimationsOn() noexcept
{
    return true;
}

bool systemTransparencyOn() noexcept
{
    return true;
}

std::optional<bool> uiAutomationClientsListening() noexcept
{
    return std::nullopt;
}

}
