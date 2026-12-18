// Platform global-hotkey registrar, virtual-key mapping, and native message parsing.
#pragma once

#include "GlobalHotkeys.h"

#include <QByteArray>

#include <cstdint>
#include <optional>

namespace gs::app {

[[nodiscard]] HotkeyRegistrar& systemHotkeyRegistrar();
[[nodiscard]] std::optional<std::uint32_t> platformHotkeyVirtualKey(Qt::Key key, Qt::KeyboardModifiers modifiers);
[[nodiscard]] std::optional<int> extractNativeHotkeyId(const void* message);
[[nodiscard]] bool isHotkeyNativeEventType(const QByteArray& eventType);

}
