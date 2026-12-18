// Windows RegisterHotKey backend and virtual-key translation for GlobalHotkeys.
#include "GlobalHotkeysPlatform.h"

#include <windows.h>

namespace gs::app {

namespace {

class WindowsHotkeyRegistrar final : public HotkeyRegistrar
{
public:
    [[nodiscard]] Result registerHotkey(int id, Qt::KeyboardModifiers modifiers, std::uint32_t key) override
    {
        UINT flags = MOD_NOREPEAT;
        if (modifiers.testFlag(Qt::ControlModifier)) {
            flags |= MOD_CONTROL;
        }
        if (modifiers.testFlag(Qt::AltModifier)) {
            flags |= MOD_ALT;
        }
        if (modifiers.testFlag(Qt::ShiftModifier)) {
            flags |= MOD_SHIFT;
        }
        if (modifiers.testFlag(Qt::MetaModifier)) {
            flags |= MOD_WIN;
        }
        if (RegisterHotKey(nullptr, id, flags, key) == FALSE) {
            return GetLastError() == ERROR_HOTKEY_ALREADY_REGISTERED ? Result::Taken : Result::Refused;
        }
        return Result::Registered;
    }

    void unregisterHotkey(int id) override { UnregisterHotKey(nullptr, id); }
};

std::optional<std::uint32_t> functionKey(Qt::Key key)
{
    const int first = static_cast<int>(Qt::Key_F1);
    const int last = static_cast<int>(Qt::Key_F35);
    const int value = static_cast<int>(key);
    if (value < first || value > last) {
        return std::nullopt;
    }
    const int number = value - first + 1;
    if (number > 24) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(VK_F1 + number - 1);
}

std::optional<std::uint32_t> namedKey(Qt::Key key)
{
    switch (key) {
    case Qt::Key_Left:
        return VK_LEFT;
    case Qt::Key_Right:
        return VK_RIGHT;
    case Qt::Key_Up:
        return VK_UP;
    case Qt::Key_Down:
        return VK_DOWN;
    case Qt::Key_Home:
        return VK_HOME;
    case Qt::Key_End:
        return VK_END;
    case Qt::Key_PageUp:
        return VK_PRIOR;
    case Qt::Key_PageDown:
        return VK_NEXT;
    case Qt::Key_Insert:
        return VK_INSERT;
    case Qt::Key_Delete:
        return VK_DELETE;
    case Qt::Key_Space:
        return VK_SPACE;
    case Qt::Key_Tab:
        return VK_TAB;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return VK_RETURN;
    case Qt::Key_Backspace:
        return VK_BACK;
    case Qt::Key_Escape:
        return VK_ESCAPE;
    case Qt::Key_Pause:
        return VK_PAUSE;
    case Qt::Key_Print:
        return VK_SNAPSHOT;
    case Qt::Key_CapsLock:
        return VK_CAPITAL;
    case Qt::Key_NumLock:
        return VK_NUMLOCK;
    case Qt::Key_ScrollLock:
        return VK_SCROLL;
    default:
        return std::nullopt;
    }
}

std::optional<std::uint32_t> keypadKey(Qt::Key key)
{
    if (key >= Qt::Key_0 && key <= Qt::Key_9) {
        return static_cast<std::uint32_t>(VK_NUMPAD0 + (static_cast<int>(key) - static_cast<int>(Qt::Key_0)));
    }
    switch (key) {
    case Qt::Key_Asterisk:
        return VK_MULTIPLY;
    case Qt::Key_Plus:
        return VK_ADD;
    case Qt::Key_Minus:
        return VK_SUBTRACT;
    case Qt::Key_Period:
        return VK_DECIMAL;
    case Qt::Key_Slash:
        return VK_DIVIDE;
    default:
        return std::nullopt;
    }
}

std::optional<std::uint32_t> typedKey(Qt::Key key)
{
    const int value = static_cast<int>(key);
    if (value < 0x20 || value > 0xFF) {
        return std::nullopt;
    }
    const SHORT scanned = VkKeyScanW(static_cast<WCHAR>(value));
    if (scanned == -1) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(scanned & 0xFF);
}

}

HotkeyRegistrar& systemHotkeyRegistrar()
{
    static WindowsHotkeyRegistrar registrar;
    return registrar;
}

std::optional<std::uint32_t> platformHotkeyVirtualKey(Qt::Key key, Qt::KeyboardModifiers modifiers)
{
    if (modifiers.testFlag(Qt::KeypadModifier)) {
        if (const std::optional<std::uint32_t> pad = keypadKey(key)) {
            return pad;
        }
    }
    if (const std::optional<std::uint32_t> fn = functionKey(key)) {
        return fn;
    }
    if (const std::optional<std::uint32_t> named = namedKey(key)) {
        return named;
    }
    return typedKey(key);
}

std::optional<int> extractNativeHotkeyId(const void* message)
{
    if (message == nullptr) {
        return std::nullopt;
    }
    const auto* msg = static_cast<const MSG*>(message);
    if (msg->message != WM_HOTKEY) {
        return std::nullopt;
    }
    return static_cast<int>(msg->wParam);
}

bool isHotkeyNativeEventType(const QByteArray& eventType)
{
    return eventType == "windows_generic_MSG";
}

}
