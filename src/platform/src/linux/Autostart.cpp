// Linux XDG autostart (.config/autostart/gamescrcpy.desktop) implementation.

#include "gs/platform/Autostart.h"
#include "gs/platform/AtomicFile.h"

#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <string>

namespace gs::platform {

namespace {

wchar_t folded(wchar_t letter) noexcept
{
    return static_cast<wchar_t>(std::towlower(static_cast<wint_t>(letter)));
}

bool sameText(std::wstring_view left, std::wstring_view right) noexcept
{
    return left.size() == right.size() &&
           std::ranges::equal(left, right, [](wchar_t a, wchar_t b) { return folded(a) == folded(b); });
}

std::filesystem::path desktopEntryPath()
{
    std::filesystem::path base;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = xdg;
    } else if (const char* home = std::getenv("HOME"); home && *home) {
        base = std::filesystem::path(home) / ".config";
    } else {
        base = "/tmp";
    }
    return base / "autostart" / "gamescrcpy.desktop";
}

std::string toUtf8(std::wstring_view w)
{
    std::string out;
    out.reserve(w.size());
    for (const wchar_t ch : w)
        out.push_back(static_cast<char>(ch));
    return out;
}

std::wstring fromUtf8(std::string_view s)
{
    return std::wstring(s.begin(), s.end());
}

}

std::wstring autostartCommandLine(const std::wstring& program)
{
    return L"\"" + program + L"\" " + std::wstring(kStartHiddenArgument);
}

std::wstring programInCommand(std::wstring_view command)
{
    while (!command.empty() && command.front() == L' ') {
        command.remove_prefix(1);
    }
    if (command.empty()) {
        return {};
    }
    if (command.front() == L'"') {
        command.remove_prefix(1);
        const std::size_t closing = command.find(L'"');
        return std::wstring(command.substr(0, closing == std::wstring_view::npos ? command.size() : closing));
    }
    const std::size_t space = command.find(L' ');
    return std::wstring(command.substr(0, space == std::wstring_view::npos ? command.size() : space));
}

bool sameAutostartCommand(std::wstring_view stored, std::wstring_view expected) noexcept
{
    if (stored.empty() || expected.empty()) {
        return false;
    }
    return sameText(stored, expected);
}

bool commandRunsProgram(std::wstring_view command, std::wstring_view program)
{
    if (command.empty() || program.empty()) {
        return false;
    }
    return sameText(programInCommand(command), program);
}

AutostartValue autostartValue(std::wstring& command)
{
    command.clear();
    std::string content;
    const auto ec = readFile(desktopEntryPath(), 16384, content);
    if (fileMissing(ec)) {
        return AutostartValue::Missing;
    }
    if (ec) {
        return AutostartValue::Unreadable;
    }

    std::size_t pos = 0;
    while (pos < content.size()) {
        auto end = content.find('\n', pos);
        if (end == std::string::npos) {
            end = content.size();
        }
        std::string_view line(content.data() + pos, end - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        if (line.starts_with("Exec=")) {
            command = fromUtf8(line.substr(5));
            return AutostartValue::Present;
        }
        pos = end + 1;
    }
    return AutostartValue::Unreadable;
}

AutostartEntry autostartEntryOf(AutostartValue value, std::wstring_view stored, std::wstring_view program)
{
    switch (value) {
    case AutostartValue::Missing:
        return AutostartEntry::Missing;
    case AutostartValue::Unreadable:
        return AutostartEntry::Unreadable;
    case AutostartValue::Present:
        break;
    }
    if (stored.empty()) {
        return AutostartEntry::Unreadable;
    }
    return commandRunsProgram(stored, program) ? AutostartEntry::ThisProgram : AutostartEntry::AnotherProgram;
}

StartupApproved startupApprovedFrom(std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.size() < 4) {
        return StartupApproved::Unknown;
    }
    const std::uint32_t state = static_cast<std::uint32_t>(bytes[0]) |
                                (static_cast<std::uint32_t>(bytes[1]) << 8) |
                                (static_cast<std::uint32_t>(bytes[2]) << 16) |
                                (static_cast<std::uint32_t>(bytes[3]) << 24);
    if (state == 2) {
        return StartupApproved::Allowed;
    }
    if (state == 3) {
        return StartupApproved::Disabled;
    }
    return StartupApproved::Unknown;
}

StartupApproved startupApproved()
{
    return StartupApproved::Allowed;
}

bool writeAutostart(const std::wstring& command)
{
    const auto path = desktopEntryPath();
    std::error_code dirEc;
    std::filesystem::create_directories(path.parent_path(), dirEc);
    if (dirEc) {
        return false;
    }
    const std::string desktop =
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=GameScrcpy\n"
        "Exec=" + toUtf8(command) + "\n"
        "X-GNOME-Autostart-enabled=true\n";
    return !writeFileAtomically(path, desktop);
}

bool removeAutostart()
{
    const auto ec = removeFile(desktopEntryPath());
    return !ec || fileMissing(ec);
}

AutostartStep autostartStep(std::wstring_view recorded, AutostartValue value, std::wstring_view stored,
                            std::wstring_view current) noexcept
{
    if (recorded.empty() || value != AutostartValue::Present) {
        return AutostartStep::None;
    }
    if (!sameAutostartCommand(stored, recorded)) {
        return AutostartStep::None;
    }
    return sameAutostartCommand(stored, current) ? AutostartStep::None : AutostartStep::Rewrite;
}

AutostartChange autostartChange(bool on, AutostartValue value, std::wstring_view stored, std::wstring_view program)
{
    if (value == AutostartValue::Unreadable) {
        return AutostartChange::Leave;
    }
    if (on) {
        const std::wstring wanted = autostartCommandLine(std::wstring(program));
        return value == AutostartValue::Present && sameAutostartCommand(stored, wanted) ? AutostartChange::Leave
                                                                                       : AutostartChange::Write;
    }
    if (value != AutostartValue::Present) {
        return AutostartChange::Leave;
    }
    return commandRunsProgram(stored, program) ? AutostartChange::Remove : AutostartChange::Leave;
}

}
