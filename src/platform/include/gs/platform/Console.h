#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace gs::platform {

enum class ConsoleStream { Out, Error };

void writeConsole(ConsoleStream stream, std::string_view text);

[[nodiscard]] std::string wideToUtf8(std::wstring_view text);
[[nodiscard]] std::wstring utf8ToWide(std::string_view text);

class ScopedInterruptHandler {
public:
    explicit ScopedInterruptHandler(std::function<void()> onInterrupt, bool consumeSignal = true);
    ~ScopedInterruptHandler();

    ScopedInterruptHandler(const ScopedInterruptHandler&) = delete;
    ScopedInterruptHandler& operator=(const ScopedInterruptHandler&) = delete;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}
