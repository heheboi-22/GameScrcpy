// Linux visibility-based occlusion detection for BackdropClock.
#include "BackdropClockPlatform.h"

#include <QtGui/QWindow>

namespace gs::ui::controls {

void registerBackdropClock(BackdropClock*, std::vector<void*>&) {}

void unregisterBackdropClock(BackdropClock*, std::vector<void*>& hooks)
{
    hooks.clear();
}

bool isWindowCoveredPlatform(const QWindow* window)
{
    return window == nullptr || !window->isVisible() || window->visibility() == QWindow::Minimized;
}

}
