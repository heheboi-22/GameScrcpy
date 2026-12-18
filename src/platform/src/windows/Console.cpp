#include "gs/platform/Console.h"

#include <windows.h>

#include <atomic>
#include <mutex>
#include <utility>

namespace gs::platform {

namespace {

std::mutex g_handlerMutex;
std::function<void()> g_callback;
std::atomic<bool> g_consume{true};
std::atomic<bool> g_active{false};

BOOL WINAPI consoleCtrlHandler(DWORD signal)
{
    const bool isBreak = signal == CTRL_C_EVENT || signal == CTRL_BREAK_EVENT;
    const bool isShutdown = signal == CTRL_CLOSE_EVENT || signal == CTRL_LOGOFF_EVENT || signal == CTRL_SHUTDOWN_EVENT;
    if (!isBreak && (!isShutdown || g_consume.load())) {
        return FALSE;
    }
    if (!g_active.load()) {
        return FALSE;
    }
    std::function<void()> fn;
    {
        const std::lock_guard lock(g_handlerMutex);
        fn = g_callback;
    }
    if (!fn) {
        return FALSE;
    }
    fn();
    return g_consume.load() ? TRUE : FALSE;
}

}

void writeConsole(ConsoleStream stream, std::string_view text)
{
    const HANDLE handle = ::GetStdHandle(stream == ConsoleStream::Out ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    if (text.empty() || handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    DWORD mode = 0;
    if (::GetConsoleMode(handle, &mode)) {
        const std::wstring wide = utf8ToWide(text);
        if (!wide.empty()) {
            ::WriteConsoleW(handle, wide.data(), static_cast<DWORD>(wide.size()), &written, nullptr);
        }
        return;
    }
    ::WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}

std::string wideToUtf8(std::wstring_view text)
{
    if (text.empty()) {
        return {};
    }
    const int size = static_cast<int>(text.size());
    const int length = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), size, nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(length), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), size, out.data(), length, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    const int size = static_cast<int>(text.size());
    const int length = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), size, nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), size, out.data(), length);
    return out;
}

struct ScopedInterruptHandler::Impl {
    bool installed = false;
};

ScopedInterruptHandler::ScopedInterruptHandler(std::function<void()> onInterrupt, bool consumeSignal)
    : m_impl(std::make_unique<Impl>())
{
    {
        const std::lock_guard lock(g_handlerMutex);
        g_callback = std::move(onInterrupt);
        g_consume.store(consumeSignal);
        g_active.store(true);
    }
    m_impl->installed = ::SetConsoleCtrlHandler(&consoleCtrlHandler, TRUE) != FALSE;
}

ScopedInterruptHandler::~ScopedInterruptHandler()
{
    if (m_impl && m_impl->installed) {
        ::SetConsoleCtrlHandler(&consoleCtrlHandler, FALSE);
    }
    g_active.store(false);
    const std::lock_guard lock(g_handlerMutex);
    g_callback = nullptr;
}

}
