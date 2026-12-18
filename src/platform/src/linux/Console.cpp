#include "gs/platform/Console.h"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <mutex>
#include <unistd.h>
#include <utility>

namespace gs::platform {

namespace {

std::mutex g_handlerMutex;
std::function<void()> g_callback;
std::atomic<bool> g_consume{true};
std::atomic<bool> g_active{false};
struct sigaction g_prevInt{};
struct sigaction g_prevTerm{};

void posixSignalHandler(int sig)
{
    if (!g_active.load()) {
        return;
    }
    if (g_callback) {
        g_callback();
    }
    if (!g_consume.load()) {
        ::signal(sig, SIG_DFL);
        ::raise(sig);
    }
}

}

void writeConsole(ConsoleStream stream, std::string_view text)
{
    if (text.empty()) {
        return;
    }
    const int fd = stream == ConsoleStream::Out ? STDOUT_FILENO : STDERR_FILENO;
    const char* data = text.data();
    std::size_t remaining = text.size();
    while (remaining > 0) {
        const ssize_t n = ::write(fd, data, remaining);
        if (n > 0) {
            data += n;
            remaining -= static_cast<std::size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

std::string wideToUtf8(std::wstring_view text)
{
    std::string out;
    out.reserve(text.size());
    for (const wchar_t wc : text) {
        const auto cp = static_cast<std::uint32_t>(wc);
        if (cp <= 0x7F) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | ((cp >> 6) & 0x1F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | ((cp >> 12) & 0x0F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back(static_cast<char>(0xF0 | ((cp >> 18) & 0x07)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::wstring utf8ToWide(std::string_view text)
{
    std::wstring out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = 0;
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < text.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < text.size()) {
            cp = ((c & 0x0F) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(text[i + 2]) & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < text.size()) {
            cp = ((c & 0x07) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(text[i + 3]) & 0x3F);
            i += 4;
        } else {
            cp = 0xFFFD;
            i += 1;
        }
        out.push_back(static_cast<wchar_t>(cp));
    }
    return out;
}

struct ScopedInterruptHandler::Impl {
    bool installed = false;
};

ScopedInterruptHandler::ScopedInterruptHandler(std::function<void()> onInterrupt, bool consumeSignal)
    : m_impl(std::make_unique<Impl>())
{
    const std::lock_guard lock(g_handlerMutex);
    g_callback = std::move(onInterrupt);
    g_consume.store(consumeSignal);
    g_active.store(true);

    struct sigaction sa{};
    sa.sa_handler = &posixSignalHandler;
    ::sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    ::sigaction(SIGINT, &sa, &g_prevInt);
    ::sigaction(SIGTERM, &sa, &g_prevTerm);
    m_impl->installed = true;
}

ScopedInterruptHandler::~ScopedInterruptHandler()
{
    const std::lock_guard lock(g_handlerMutex);
    if (m_impl && m_impl->installed) {
        ::sigaction(SIGINT, &g_prevInt, nullptr);
        ::sigaction(SIGTERM, &g_prevTerm, nullptr);
    }
    g_active.store(false);
    g_callback = nullptr;
}

}
