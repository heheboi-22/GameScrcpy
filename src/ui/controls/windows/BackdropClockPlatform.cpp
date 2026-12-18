// Windows DWM/WinEventHook occlusion detection for BackdropClock.
#include "BackdropClockPlatform.h"

#include "BackdropClock.h"

#include <QtGui/QWindow>

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

#include <windows.h>
#include <dwmapi.h>

namespace gs::ui::controls {

namespace {

std::vector<BackdropClock*>& clocks()
{
    static std::vector<BackdropClock*> all;
    return all;
}

void CALLBACK windowEvent(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD)
{
    if (window == nullptr || object != OBJID_WINDOW || child != CHILDID_SELF ||
        GetAncestor(window, GA_ROOT) != window) {
        return;
    }
    for (BackdropClock* clock : clocks()) {
        clock->windowsMoved();
    }
}

bool cloaked(HWND window)
{
    BOOL hidden = FALSE;
    return SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &hidden, sizeof(hidden))) && hidden != FALSE;
}

RECT boundsOf(HWND window)
{
    RECT bounds{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        GetWindowRect(window, &bounds);
    }
    return bounds;
}

bool opaque(HWND window)
{
    const LONG_PTR extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if ((extended & WS_EX_TRANSPARENT) != 0) {
        return false;
    }
    if ((extended & WS_EX_LAYERED) == 0) {
        return true;
    }
    BYTE alpha = 0;
    DWORD flags = 0;
    return GetLayeredWindowAttributes(window, nullptr, &alpha, &flags) != FALSE && (flags & LWA_ALPHA) != 0 &&
           alpha == 255;
}

bool hidesBelow(HWND window)
{
    return IsWindowVisible(window) != FALSE && IsIconic(window) == FALSE && !cloaked(window) && opaque(window);
}

}

void registerBackdropClock(BackdropClock* clock, std::vector<void*>& hooks)
{
    clocks().push_back(clock);
    constexpr std::array<std::pair<DWORD, DWORD>, 6> kEvents{{
        {EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND},
        {EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND},
        {EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND},
        {EVENT_OBJECT_SHOW, EVENT_OBJECT_HIDE},
        {EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE},
        {EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED},
    }};
    for (const auto& [first, last] : kEvents) {
        if (HWINEVENTHOOK hook = SetWinEventHook(first, last, nullptr, windowEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
            hook != nullptr) {
            hooks.push_back(hook);
        }
    }
}

void unregisterBackdropClock(BackdropClock* clock, std::vector<void*>& hooks)
{
    for (void* hook : hooks) {
        UnhookWinEvent(static_cast<HWINEVENTHOOK>(hook));
    }
    hooks.clear();
    std::erase(clocks(), clock);
}

bool isWindowCoveredPlatform(const QWindow* window)
{
    if (window == nullptr || !window->isVisible() || window->visibility() == QWindow::Minimized) {
        return true;
    }
    auto* own = reinterpret_cast<HWND>(window->winId());
    if (own == nullptr || IsWindowVisible(own) == FALSE || IsIconic(own) != FALSE || cloaked(own)) {
        return true;
    }
    const RECT bounds = boundsOf(own);
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const RECT desktop{left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN), top + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
    RECT shown{};
    if (IntersectRect(&shown, &bounds, &desktop) == FALSE) {
        return true;
    }
    HRGN uncovered = CreateRectRgnIndirect(&shown);
    if (uncovered == nullptr) {
        return false;
    }
    bool gone = false;
    for (HWND above = GetWindow(own, GW_HWNDPREV); above != nullptr && !gone; above = GetWindow(above, GW_HWNDPREV)) {
        if (!hidesBelow(above)) {
            continue;
        }
        const RECT over = boundsOf(above);
        HRGN cut = CreateRectRgnIndirect(&over);
        if (cut == nullptr) {
            continue;
        }
        gone = CombineRgn(uncovered, uncovered, cut, RGN_DIFF) == NULLREGION;
        DeleteObject(cut);
    }
    DeleteObject(uncovered);
    return gone;
}

}
