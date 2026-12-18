// Windows native window message handling for GridWindow and MirrorWindow.
#include "NativeWindowEvents.h"

#include "WindowShape.h"

#include <QQuickWindow>

#include <algorithm>
#include <cstdint>

#include <windows.h>

namespace gs::app {

namespace {

ShapeEdge edgeOf(WPARAM edge)
{
    switch (edge) {
    case WMSZ_LEFT:
        return ShapeEdge::Left;
    case WMSZ_RIGHT:
        return ShapeEdge::Right;
    case WMSZ_TOP:
        return ShapeEdge::Top;
    case WMSZ_BOTTOM:
        return ShapeEdge::Bottom;
    case WMSZ_TOPLEFT:
        return ShapeEdge::TopLeft;
    case WMSZ_TOPRIGHT:
        return ShapeEdge::TopRight;
    case WMSZ_BOTTOMLEFT:
        return ShapeEdge::BottomLeft;
    case WMSZ_BOTTOMRIGHT:
        return ShapeEdge::BottomRight;
    default:
        return ShapeEdge::None;
    }
}

}

bool isGridActivationNativeEvent(const QByteArray& eventType, const void* message)
{
    if (eventType != "windows_generic_MSG" || message == nullptr) {
        return false;
    }
    const auto* msg = static_cast<const MSG*>(message);
    return msg->message == WM_ACTIVATEAPP || msg->message == WM_ACTIVATE || msg->message == WM_SETFOCUS ||
           msg->message == WM_KILLFOCUS;
}

MirrorNativeEventKind classifyMirrorNativeEvent(const QByteArray& eventType, const void* message)
{
    if (eventType != "windows_generic_MSG" || message == nullptr) {
        return MirrorNativeEventKind::None;
    }
    const auto* msg = static_cast<const MSG*>(message);
    if (msg->message == WM_ENTERSIZEMOVE) {
        return MirrorNativeEventKind::EnterSizeMove;
    }
    if (msg->message == WM_EXITSIZEMOVE) {
        return MirrorNativeEventKind::ExitSizeMove;
    }
    if (msg->message == WM_SIZING) {
        return MirrorNativeEventKind::Sizing;
    }
    if (msg->message == WM_ACTIVATEAPP || msg->message == WM_ACTIVATE || msg->message == WM_SETFOCUS ||
        msg->message == WM_KILLFOCUS || msg->message == WM_DISPLAYCHANGE || msg->message == WM_WINDOWPOSCHANGED) {
        return MirrorNativeEventKind::RestoreClip;
    }
    return MirrorNativeEventKind::None;
}

bool shapeMirrorNativeSizing(const QQuickWindow& window, const void* message, const MirrorSizingParams& params,
                             QRect& lastProposal)
{
    const auto* msg = static_cast<const MSG*>(message);
    const auto hwnd = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(window.winId()));
    auto* proposed = reinterpret_cast<RECT*>(msg->lParam);
    if (hwnd == nullptr || msg->hwnd != hwnd || proposed == nullptr) {
        return false;
    }
    RECT windowRect{};
    RECT clientRect{};
    POINT origin{};
    if (!GetWindowRect(hwnd, &windowRect) || !GetClientRect(hwnd, &clientRect) || !ClientToScreen(hwnd, &origin)) {
        return false;
    }
    MONITORINFO monitor{};
    monitor.cbSize = static_cast<DWORD>(sizeof(MONITORINFO));
    const HMONITOR nearest = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (nearest == nullptr || !GetMonitorInfoW(nearest, &monitor)) {
        return false;
    }
    const qreal ratio = params.devicePixelRatio;
    const int frameLeft = static_cast<int>(origin.x - windowRect.left);
    const int frameTop = static_cast<int>(origin.y - windowRect.top);
    const int frameRight = static_cast<int>(windowRect.right - (origin.x + clientRect.right));
    const int frameBottom = static_cast<int>(windowRect.bottom - (origin.y + clientRect.bottom));
    const QMargins chrome(frameLeft + qRound(params.reserved.left() * ratio),
                          frameTop + qRound(params.reserved.top() * ratio),
                          frameRight + qRound(params.reserved.right() * ratio),
                          frameBottom + qRound(params.reserved.bottom() * ratio));
    const QSize least(
        std::max(1, qRound((params.leastClient.width() - params.reserved.left() - params.reserved.right()) * ratio)),
        std::max(1, qRound((params.leastClient.height() - params.reserved.top() - params.reserved.bottom()) * ratio)));
    const QRect current(static_cast<int>(windowRect.left), static_cast<int>(windowRect.top),
                        static_cast<int>(windowRect.right - windowRect.left),
                        static_cast<int>(windowRect.bottom - windowRect.top));
    const QRect wanted(static_cast<int>(proposed->left), static_cast<int>(proposed->top),
                       static_cast<int>(proposed->right - proposed->left),
                       static_cast<int>(proposed->bottom - proposed->top));
    const QRect previous = lastProposal.isValid() ? lastProposal : current;
    lastProposal = wanted;
    const WindowShape shape{
        wanted,
        previous,
        edgeOf(msg->wParam),
        params.aspect,
        chrome,
        least,
        QRect(static_cast<int>(monitor.rcWork.left), static_cast<int>(monitor.rcWork.top),
              static_cast<int>(monitor.rcWork.right - monitor.rcWork.left),
              static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top)),
    };
    const QRect shaped = shapedWindowRect(shape);
    if (shaped == wanted || shaped.isEmpty()) {
        return false;
    }
    proposed->left = shaped.left();
    proposed->top = shaped.top();
    proposed->right = shaped.right() + 1;
    proposed->bottom = shaped.bottom() + 1;
    return true;
}

}
