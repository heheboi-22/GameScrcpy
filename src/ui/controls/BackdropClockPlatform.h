// Platform hooks for detecting window occlusion in BackdropClock.
#pragma once

#include <vector>

class BackdropClock;
class QWindow;

namespace gs::ui::controls {

void registerBackdropClock(BackdropClock* clock, std::vector<void*>& hooks);
void unregisterBackdropClock(BackdropClock* clock, std::vector<void*>& hooks);
[[nodiscard]] bool isWindowCoveredPlatform(const QWindow* window);

}
