// Linux cursor geometry and pointer pinning helpers.

#include "gs/platform/Cursor.h"

#include <algorithm>
#include <cmath>

namespace gs::platform {

std::optional<ScreenArea> clientArea(std::uintptr_t /*window*/) noexcept
{
    return std::nullopt;
}

std::optional<ScreenPoint> cursorPosition() noexcept
{
    return std::nullopt;
}

std::optional<ScreenArea> pinnedArea(const ScreenArea& client, double x, double y) noexcept
{
    if (client.width <= 0 || client.height <= 0 || !std::isfinite(x) || !std::isfinite(y))
        return std::nullopt;
    const double cx = std::clamp(x, 0.0, 1.0);
    const double cy = std::clamp(y, 0.0, 1.0);
    const int px = client.x + static_cast<int>(std::lround(cx * static_cast<double>(client.width - 1)));
    const int py = client.y + static_cast<int>(std::lround(cy * static_cast<double>(client.height - 1)));
    return ScreenArea{px, py, 1, 1};
}

bool clipMatches(const ScreenArea& /*area*/) noexcept
{
    return false;
}

bool pinCursorInClientArea(std::uintptr_t /*window*/, double /*x*/, double /*y*/) noexcept
{
    return false;
}

void releaseCursorClip() noexcept
{
}

CaptionHover captionHoverOf(const void* /*message*/, std::uintptr_t /*window*/) noexcept
{
    return CaptionHover::Unrelated;
}

bool pointerOnCaption(std::uintptr_t /*window*/) noexcept
{
    return false;
}

}
