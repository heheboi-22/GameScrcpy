// Linux single-instance running marker using flock() with process-local refcounting.

#include "gs/platform/RunningMarker.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/file.h>
#include <unistd.h>
#include <unordered_map>

namespace gs::platform {

namespace {

bool startsWithIgnoringCase(std::wstring_view text, std::wstring_view prefix) noexcept
{
    if (text.size() < prefix.size()) {
        return false;
    }
    return std::equal(prefix.begin(), prefix.end(), text.begin(), [](wchar_t a, wchar_t b) {
        return std::towlower(static_cast<wint_t>(a)) == std::towlower(static_cast<wint_t>(b));
    });
}

std::string lockPath(std::wstring_view name)
{
    if (startsWithIgnoringCase(name, L"Global\\")) {
        name.remove_prefix(7);
    } else if (startsWithIgnoringCase(name, L"Local\\")) {
        name.remove_prefix(6);
    }
    std::string dir;
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && *xdg) {
        dir = xdg;
    } else {
        dir = "/tmp";
    }
    std::string safe;
    safe.reserve(name.size());
    for (const wchar_t ch : name) {
        if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9') || ch == L'-' ||
            ch == L'_' || ch == L'.') {
            safe.push_back(static_cast<char>(ch));
        } else {
            safe.push_back('_');
        }
    }
    return dir + "/gamescrcpy-" + safe + ".lock";
}

struct LockEntry {
    int fd = -1;
    std::size_t refs = 0;
};

struct LockRegistry {
    std::mutex mutex;
    std::unordered_map<std::string, LockEntry> held;
};

LockRegistry& registry()
{
    static LockRegistry instance;
    return instance;
}

}

RunningMarker::RunningMarker(std::wstring_view name)
{
    const auto path = lockPath(name);
    auto& reg = registry();
    const std::scoped_lock lock(reg.mutex);
    if (const auto it = reg.held.find(path); it != reg.held.end()) {
        ++it->second.refs;
        m_local = new std::string(path);
        return;
    }
    const int fd = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) {
        return;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        return;
    }
    reg.held.emplace(path, LockEntry{fd, 1});
    m_local = new std::string(path);
}

RunningMarker::~RunningMarker()
{
    if (m_local != nullptr) {
        auto* path = static_cast<std::string*>(m_local);
        m_local = nullptr;
        auto& reg = registry();
        {
            const std::scoped_lock lock(reg.mutex);
            if (const auto it = reg.held.find(*path); it != reg.held.end()) {
                if (--it->second.refs == 0) {
                    ::flock(it->second.fd, LOCK_UN);
                    ::close(it->second.fd);
                    reg.held.erase(it);
                }
            }
        }
        delete path;
    }
}

bool runningMarkerPresent(std::wstring_view name) noexcept
{
    try {
        const auto path = lockPath(name);
        auto& reg = registry();
        {
            const std::scoped_lock lock(reg.mutex);
            if (reg.held.contains(path)) {
                return true;
            }
        }
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        const bool locked = (::flock(fd, LOCK_EX | LOCK_NB) != 0);
        if (!locked) {
            ::flock(fd, LOCK_UN);
        }
        ::close(fd);
        return locked;
    } catch (...) {
        return false;
    }
}

}
