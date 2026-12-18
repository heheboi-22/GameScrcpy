// Linux global-hotkey registrar stub behind GlobalHotkeysPlatform.
#include "GlobalHotkeysPlatform.h"

namespace gs::app {

namespace {

class LinuxHotkeyRegistrar final : public HotkeyRegistrar
{
public:
    [[nodiscard]] Result registerHotkey(int, Qt::KeyboardModifiers, std::uint32_t) override
    {
        return Result::Refused;
    }

    void unregisterHotkey(int) override {}
};

}

HotkeyRegistrar& systemHotkeyRegistrar()
{
    static LinuxHotkeyRegistrar registrar;
    return registrar;
}

std::optional<std::uint32_t> platformHotkeyVirtualKey(Qt::Key key, Qt::KeyboardModifiers)
{
    return static_cast<std::uint32_t>(key);
}

std::optional<int> extractNativeHotkeyId(const void*)
{
    return std::nullopt;
}

bool isHotkeyNativeEventType(const QByteArray&)
{
    return false;
}

}
