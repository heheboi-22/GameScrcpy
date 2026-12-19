// Linux Qt/Wayland input capture and pointer lock bridge feeding gs::platform::InputCapture.

#include "PlatformInputBridge.h"

#include <gs/input/DeviceEvents.h>
#include <gs/platform/InputCapture.h>

#include <QCursor>
#include <QEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QObject>
#include <QWheelEvent>
#include <QWindow>
#include <QtLogging>

#include <cstdint>
#include <cstring>
#include <optional>

#if defined(GS_HAS_WAYLAND_INPUT)
#include <qpa/qplatformnativeinterface.h>
#include <wayland-client.h>

#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "relative-pointer-unstable-v1-client-protocol.h"
#endif

namespace gs::app {

namespace {

std::optional<platform::RawKey> evdevToRawKey(std::uint32_t evdev, bool released) noexcept
{
    if ((evdev >= 1 && evdev <= 83) || evdev == 86 || evdev == 87 || evdev == 88) {
        return platform::RawKey{static_cast<std::uint16_t>(evdev), false, false, released};
    }
    switch (evdev) {
    case 96: return platform::RawKey{0x1C, true, false, released};
    case 97: return platform::RawKey{0x1D, true, false, released};
    case 98: return platform::RawKey{0x35, true, false, released};
    case 99: return platform::RawKey{0x37, true, false, released};
    case 100: return platform::RawKey{0x38, true, false, released};
    case 102: return platform::RawKey{0x47, true, false, released};
    case 103: return platform::RawKey{0x48, true, false, released};
    case 104: return platform::RawKey{0x49, true, false, released};
    case 105: return platform::RawKey{0x4B, true, false, released};
    case 106: return platform::RawKey{0x4D, true, false, released};
    case 107: return platform::RawKey{0x4F, true, false, released};
    case 108: return platform::RawKey{0x50, true, false, released};
    case 109: return platform::RawKey{0x51, true, false, released};
    case 110: return platform::RawKey{0x52, true, false, released};
    case 111: return platform::RawKey{0x53, true, false, released};
    case 119: return platform::RawKey{0x46, true, false, released};
    case 125: return platform::RawKey{0x5B, true, false, released};
    case 126: return platform::RawKey{0x5C, true, false, released};
    case 127: return platform::RawKey{0x5D, true, false, released};
    default: return std::nullopt;
    }
}

std::optional<platform::RawKey> qtKeyFallback(int key, bool released) noexcept
{
    switch (key) {
    case Qt::Key_Escape: return platform::RawKey{0x01, false, false, released};
    case Qt::Key_1: return platform::RawKey{0x02, false, false, released};
    case Qt::Key_2: return platform::RawKey{0x03, false, false, released};
    case Qt::Key_3: return platform::RawKey{0x04, false, false, released};
    case Qt::Key_4: return platform::RawKey{0x05, false, false, released};
    case Qt::Key_5: return platform::RawKey{0x06, false, false, released};
    case Qt::Key_6: return platform::RawKey{0x07, false, false, released};
    case Qt::Key_7: return platform::RawKey{0x08, false, false, released};
    case Qt::Key_8: return platform::RawKey{0x09, false, false, released};
    case Qt::Key_9: return platform::RawKey{0x0A, false, false, released};
    case Qt::Key_0: return platform::RawKey{0x0B, false, false, released};
    case Qt::Key_Backspace: return platform::RawKey{0x0E, false, false, released};
    case Qt::Key_Tab: return platform::RawKey{0x0F, false, false, released};
    case Qt::Key_Q: return platform::RawKey{0x10, false, false, released};
    case Qt::Key_W: return platform::RawKey{0x11, false, false, released};
    case Qt::Key_E: return platform::RawKey{0x12, false, false, released};
    case Qt::Key_R: return platform::RawKey{0x13, false, false, released};
    case Qt::Key_T: return platform::RawKey{0x14, false, false, released};
    case Qt::Key_Y: return platform::RawKey{0x15, false, false, released};
    case Qt::Key_U: return platform::RawKey{0x16, false, false, released};
    case Qt::Key_I: return platform::RawKey{0x17, false, false, released};
    case Qt::Key_O: return platform::RawKey{0x18, false, false, released};
    case Qt::Key_P: return platform::RawKey{0x19, false, false, released};
    case Qt::Key_Return: return platform::RawKey{0x1C, false, false, released};
    case Qt::Key_Control: return platform::RawKey{0x1D, false, false, released};
    case Qt::Key_A: return platform::RawKey{0x1E, false, false, released};
    case Qt::Key_S: return platform::RawKey{0x1F, false, false, released};
    case Qt::Key_D: return platform::RawKey{0x20, false, false, released};
    case Qt::Key_F: return platform::RawKey{0x21, false, false, released};
    case Qt::Key_G: return platform::RawKey{0x22, false, false, released};
    case Qt::Key_H: return platform::RawKey{0x23, false, false, released};
    case Qt::Key_J: return platform::RawKey{0x24, false, false, released};
    case Qt::Key_K: return platform::RawKey{0x25, false, false, released};
    case Qt::Key_L: return platform::RawKey{0x26, false, false, released};
    case Qt::Key_QuoteLeft:
    case Qt::Key_AsciiTilde: return platform::RawKey{0x29, false, false, released};
    case Qt::Key_Shift: return platform::RawKey{0x2A, false, false, released};
    case Qt::Key_Z: return platform::RawKey{0x2C, false, false, released};
    case Qt::Key_X: return platform::RawKey{0x2D, false, false, released};
    case Qt::Key_C: return platform::RawKey{0x2E, false, false, released};
    case Qt::Key_V: return platform::RawKey{0x2F, false, false, released};
    case Qt::Key_B: return platform::RawKey{0x30, false, false, released};
    case Qt::Key_N: return platform::RawKey{0x31, false, false, released};
    case Qt::Key_M: return platform::RawKey{0x32, false, false, released};
    case Qt::Key_Alt: return platform::RawKey{0x38, false, false, released};
    case Qt::Key_Space: return platform::RawKey{0x39, false, false, released};
    default: return std::nullopt;
    }
}

std::uint16_t mouseButtonFlag(Qt::MouseButton button, bool down) noexcept
{
    using namespace gs::input::rawmouse;
    switch (button) {
    case Qt::LeftButton: return down ? kLeftDown : kLeftUp;
    case Qt::RightButton: return down ? kRightDown : kRightUp;
    case Qt::MiddleButton: return down ? kMiddleDown : kMiddleUp;
    case Qt::BackButton: return down ? kX1Down : kX1Up;
    case Qt::ForwardButton: return down ? kX2Down : kX2Up;
    default: return 0;
    }
}

QWindow* findWindowById(std::uintptr_t windowId)
{
    if (windowId == 0 || qGuiApp == nullptr) {
        return nullptr;
    }
    for (QWindow* window : QGuiApplication::allWindows()) {
        if (window != nullptr && static_cast<std::uintptr_t>(window->winId()) == windowId) {
            return window;
        }
    }
    return nullptr;
}

}

struct PlatformInputBridge::Impl final : public QObject {
    platform::InputCapture& capture;
    std::uintptr_t targetWindow = 0;
    bool pointerLocked = false;
    bool installed = false;
    bool warping = false;

#if defined(GS_HAS_WAYLAND_INPUT)
    bool waylandProbed = false;
    wl_display* wlDisplay = nullptr;
    wl_registry* wlRegistry = nullptr;
    zwp_pointer_constraints_v1* pointerConstraints = nullptr;
    zwp_relative_pointer_manager_v1* relativeManager = nullptr;
    zwp_locked_pointer_v1* lockedPointer = nullptr;
    zwp_relative_pointer_v1* relativePointer = nullptr;
    bool wlLockActive = false;
#endif

    explicit Impl(platform::InputCapture& cap)
        : capture(cap)
    {
        if (qGuiApp != nullptr) {
            qGuiApp->installEventFilter(this);
            installed = true;
        }
    }

    ~Impl() override
    {
        releaseWaylandLock();
#if defined(GS_HAS_WAYLAND_INPUT)
        if (relativeManager != nullptr) {
            zwp_relative_pointer_manager_v1_destroy(relativeManager);
            relativeManager = nullptr;
        }
        if (pointerConstraints != nullptr) {
            zwp_pointer_constraints_v1_destroy(pointerConstraints);
            pointerConstraints = nullptr;
        }
        if (wlRegistry != nullptr) {
            wl_registry_destroy(wlRegistry);
            wlRegistry = nullptr;
        }
#endif
        if (installed && qGuiApp != nullptr) {
            qGuiApp->removeEventFilter(this);
        }
    }

#if defined(GS_HAS_WAYLAND_INPUT)
    static void onRegistryGlobal(void* data, wl_registry* registry, std::uint32_t name, const char* interface,
                                 std::uint32_t version)
    {
        auto* self = static_cast<Impl*>(data);
        if (std::strcmp(interface, zwp_pointer_constraints_v1_interface.name) == 0 &&
            self->pointerConstraints == nullptr) {
            self->pointerConstraints = static_cast<zwp_pointer_constraints_v1*>(
                wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1));
        } else if (std::strcmp(interface, zwp_relative_pointer_manager_v1_interface.name) == 0 &&
                   self->relativeManager == nullptr) {
            self->relativeManager = static_cast<zwp_relative_pointer_manager_v1*>(
                wl_registry_bind(registry, name, &zwp_relative_pointer_manager_v1_interface, 1));
        }
        static_cast<void>(version);
    }

    static void onRegistryGlobalRemove(void* /*data*/, wl_registry* /*registry*/, std::uint32_t /*name*/)
    {
    }

    static void onRelativeMotion(void* data, zwp_relative_pointer_v1* /*pointer*/, std::uint32_t /*utimeHi*/,
                                 std::uint32_t /*utimeLo*/, wl_fixed_t /*dx*/, wl_fixed_t /*dy*/,
                                 wl_fixed_t dxUnaccel, wl_fixed_t dyUnaccel)
    {
        auto* self = static_cast<Impl*>(data);
        if (!self->pointerLocked || self->targetWindow == 0) {
            return;
        }
        const double dx = wl_fixed_to_double(dxUnaccel);
        const double dy = wl_fixed_to_double(dyUnaccel);
        if (dx != 0.0 || dy != 0.0) {
            self->capture.feedMouse(platform::RawMouse{0, 0, 0, 0, dx, dy}, platform::InputCapture::now());
        }
    }

    static void onPointerLocked(void* data, zwp_locked_pointer_v1* /*locked*/)
    {
        static_cast<Impl*>(data)->wlLockActive = true;
    }

    static void onPointerUnlocked(void* data, zwp_locked_pointer_v1* /*locked*/)
    {
        static_cast<Impl*>(data)->wlLockActive = false;
    }

    static constexpr wl_registry_listener kRegistryListener{&onRegistryGlobal, &onRegistryGlobalRemove};
    static constexpr zwp_relative_pointer_v1_listener kRelativeListener{&onRelativeMotion};
    static constexpr zwp_locked_pointer_v1_listener kLockedPointerListener{&onPointerLocked, &onPointerUnlocked};

    void ensureWayland()
    {
        if (waylandProbed || qGuiApp == nullptr) {
            return;
        }
        waylandProbed = true;
        if (!QGuiApplication::platformName().startsWith(QStringLiteral("wayland"))) {
            return;
        }
        auto* wlApp = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
        if (wlApp == nullptr) {
            return;
        }
        wlDisplay = wlApp->display();
        if (wlDisplay == nullptr) {
            return;
        }
        wlRegistry = wl_display_get_registry(wlDisplay);
        if (wlRegistry == nullptr) {
            return;
        }
        wl_registry_add_listener(wlRegistry, &kRegistryListener, this);
        wl_display_roundtrip(wlDisplay);
    }
#endif

    void releaseWaylandLock()
    {
#if defined(GS_HAS_WAYLAND_INPUT)
        if (relativePointer != nullptr) {
            zwp_relative_pointer_v1_destroy(relativePointer);
            relativePointer = nullptr;
        }
        if (lockedPointer != nullptr) {
            zwp_locked_pointer_v1_destroy(lockedPointer);
            lockedPointer = nullptr;
        }
        wlLockActive = false;
        if (wlDisplay != nullptr) {
            wl_display_flush(wlDisplay);
        }
#endif
    }

    void syncPointerLock()
    {
        releaseWaylandLock();
        if (!pointerLocked || targetWindow == 0 || qGuiApp == nullptr) {
            return;
        }
        QWindow* win = findWindowById(targetWindow);
        if (win == nullptr) {
            return;
        }
#if defined(GS_HAS_WAYLAND_INPUT)
        ensureWayland();
        if (wlDisplay != nullptr) {
            auto* wlApp = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
            wl_pointer* pointer = wlApp != nullptr ? wlApp->pointer() : nullptr;
            auto* native = QGuiApplication::platformNativeInterface();
            auto* surface = native != nullptr
                ? static_cast<wl_surface*>(native->nativeResourceForWindow("surface", win))
                : nullptr;
            if (pointerConstraints != nullptr && surface != nullptr && pointer != nullptr) {
                lockedPointer = zwp_pointer_constraints_v1_lock_pointer(
                    pointerConstraints, surface, pointer, nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
                if (lockedPointer != nullptr) {
                    zwp_locked_pointer_v1_add_listener(lockedPointer, &kLockedPointerListener, this);
                    const QSize size = win->size();
                    if (size.width() > 0 && size.height() > 0) {
                        zwp_locked_pointer_v1_set_cursor_position_hint(
                            lockedPointer, wl_fixed_from_double(size.width() * 0.5),
                            wl_fixed_from_double(size.height() * 0.5));
                    }
                    wl_surface_commit(surface);
                }
            }
            if (relativeManager != nullptr && pointer != nullptr) {
                relativePointer = zwp_relative_pointer_manager_v1_get_relative_pointer(relativeManager, pointer);
                if (relativePointer != nullptr) {
                    zwp_relative_pointer_v1_add_listener(relativePointer, &kRelativeListener, this);
                }
            }
            wl_display_flush(wlDisplay);
            qInfo("wayland pointer lock: constraint=%s relative=%s (pointer=%s surface=%s)",
                  lockedPointer != nullptr ? "yes" : "no", relativePointer != nullptr ? "yes" : "no",
                  pointer != nullptr ? "yes" : "no", surface != nullptr ? "yes" : "no");
        }
#endif
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (targetWindow == 0 || event == nullptr) {
            return false;
        }
        const auto* window = qobject_cast<const QWindow*>(watched);
        if (window == nullptr || static_cast<std::uintptr_t>(window->winId()) != targetWindow) {
            return false;
        }

        const QEvent::Type type = event->type();
#if defined(GS_HAS_WAYLAND_INPUT)
        if (pointerLocked && (type == QEvent::Enter || type == QEvent::FocusIn) &&
            (lockedPointer == nullptr || relativePointer == nullptr)) {
            syncPointerLock();
        }
#endif
        if (type == QEvent::KeyPress || type == QEvent::KeyRelease) {
            const auto* keyEvent = static_cast<const QKeyEvent*>(event);
            if (keyEvent->isAutoRepeat()) {
                return false;
            }
            const bool released = (type == QEvent::KeyRelease);
            const quint32 native = keyEvent->nativeScanCode();
            std::optional<platform::RawKey> raw =
                native >= 8 ? evdevToRawKey(native - 8, released) : std::nullopt;
            if (!raw) {
                raw = qtKeyFallback(keyEvent->key(), released);
            }
            if (raw) {
                capture.feedKey(*raw, platform::InputCapture::now());
            }
            return false;
        }

        if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease ||
            type == QEvent::MouseButtonDblClick) {
            const auto* mouseEvent = static_cast<const QMouseEvent*>(event);
            const bool down = (type != QEvent::MouseButtonRelease);
            const std::uint16_t flag = mouseButtonFlag(mouseEvent->button(), down);
            if (flag != 0) {
                capture.feedMouse(platform::RawMouse{0, 0, flag, 0}, platform::InputCapture::now());
            }
            return false;
        }

        if (type == QEvent::Wheel) {
            const auto* wheelEvent = static_cast<const QWheelEvent*>(event);
            const QPoint delta = wheelEvent->angleDelta();
            if (delta.y() != 0) {
                capture.feedMouse(
                    platform::RawMouse{0, 0, gs::input::rawmouse::kWheel, static_cast<std::int16_t>(delta.y())},
                    platform::InputCapture::now());
            }
            if (delta.x() != 0) {
                capture.feedMouse(
                    platform::RawMouse{0, 0, gs::input::rawmouse::kHorizontalWheel,
                                       static_cast<std::int16_t>(delta.x())},
                    platform::InputCapture::now());
            }
            return false;
        }

        if (type == QEvent::MouseMove && pointerLocked) {
#if defined(GS_HAS_WAYLAND_INPUT)
            if (relativePointer != nullptr) {
                return true;
            }
#endif
            if (warping) {
                warping = false;
                return false;
            }
            const auto* mouseEvent = static_cast<const QMouseEvent*>(event);
            const QPoint center = window->geometry().center();
            const QPoint global = mouseEvent->globalPosition().toPoint();
            const int dx = global.x() - center.x();
            const int dy = global.y() - center.y();
            if (dx != 0 || dy != 0) {
                capture.feedMouse(platform::RawMouse{dx, dy, 0, 0}, platform::InputCapture::now());
                warping = true;
                QCursor::setPos(center);
            }
            return false;
        }

        return false;
    }
};

PlatformInputBridge::PlatformInputBridge(platform::InputCapture& capture)
    : m_impl(std::make_unique<Impl>(capture))
{
}

PlatformInputBridge::~PlatformInputBridge() = default;

void PlatformInputBridge::setCaptureTarget(std::uintptr_t window)
{
    if (!m_impl || m_impl->targetWindow == window) {
        return;
    }
    m_impl->targetWindow = window;
    m_impl->syncPointerLock();
}

void PlatformInputBridge::setPointerLocked(bool locked)
{
    if (!m_impl || m_impl->pointerLocked == locked) {
        return;
    }
    m_impl->pointerLocked = locked;
    m_impl->syncPointerLock();
}

}
