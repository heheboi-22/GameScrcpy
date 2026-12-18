#include "gs/platform/Process.h"

#include <windows.h>

#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace gs::platform {

namespace {

std::wstring widenUtf8(std::string_view text)
{
    if (text.empty()) {
        return {};
    }
    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), needed);
    return out;
}

std::string narrowUtf8(std::wstring_view text)
{
    if (text.empty()) {
        return {};
    }
    const int needed = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0,
                                             nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring quoteArg(const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring quoted = L"\"";
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            quoted.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(*it);
        }
    }
    quoted.push_back(L'"');
    return quoted;
}

}

ProcessResult runProcess(const std::filesystem::path& executable,
                         std::span<const std::string> args,
                         std::chrono::milliseconds timeout,
                         const std::stop_token& stop)
{
    ProcessResult result;
    std::wstring commandLine = L"\"" + executable.native() + L"\"";
    for (const auto& arg : args) {
        commandLine.push_back(L' ');
        commandLine += quoteArg(widenUtf8(arg));
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!::CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        result.osError = static_cast<std::uint32_t>(::GetLastError());
        return result;
    }
    result.started = true;
    ::CloseHandle(process.hThread);
    HANDLE const raw = process.hProcess;
    const auto closer = std::unique_ptr<void, decltype(&::CloseHandle)>(raw, &::CloseHandle);
    const std::stop_callback cancel(stop, [handle = raw] { ::TerminateProcess(handle, 1); });

    const DWORD waitMs = timeout.count() < 0 ? INFINITE : static_cast<DWORD>(timeout.count());
    const DWORD waited = ::WaitForSingleObject(raw, waitMs);
    DWORD exitCode = 0;
    ::GetExitCodeProcess(raw, &exitCode);
    result.exitCode = static_cast<int>(exitCode);
    if (stop.stop_requested()) {
        result.cancelled = true;
    } else if (waited != WAIT_OBJECT_0) {
        result.timedOut = true;
        ::TerminateProcess(raw, 1);
    }
    return result;
}

ProcessCaptureResult runProcessCapture(const std::filesystem::path& executable,
                                       std::span<const std::string> args,
                                       const std::filesystem::path& workingDirectory,
                                       std::chrono::milliseconds timeout)
{
    ProcessCaptureResult result;
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    HANDLE readEnd = nullptr;
    HANDLE writeEnd = nullptr;
    if (!::CreatePipe(&readEnd, &writeEnd, &security, 0)) {
        return result;
    }
    ::SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = writeEnd;
    startup.hStdError = writeEnd;

    std::wstring commandLine = L"\"" + executable.native() + L"\"";
    for (const auto& arg : args) {
        commandLine.push_back(L' ');
        commandLine += quoteArg(widenUtf8(arg));
    }

    PROCESS_INFORMATION process{};
    const wchar_t* cwd = workingDirectory.empty() ? nullptr : workingDirectory.c_str();
    const BOOL created = ::CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                          nullptr, cwd, &startup, &process);
    ::CloseHandle(writeEnd);
    if (created) {
        result.started = true;
        std::thread reader([readEnd, &output = result.output] {
            char buffer[4096];
            DWORD read = 0;
            while (::ReadFile(readEnd, buffer, sizeof(buffer), &read, nullptr) && read > 0) {
                output.append(buffer, read);
            }
        });
        const DWORD waitMs = timeout.count() < 0 ? INFINITE : static_cast<DWORD>(timeout.count());
        if (::WaitForSingleObject(process.hProcess, waitMs) == WAIT_TIMEOUT) {
            result.timedOut = true;
            ::TerminateProcess(process.hProcess, 1);
        }
        ::WaitForSingleObject(process.hProcess, INFINITE);
        DWORD exitCode = 0;
        if (!::GetExitCodeProcess(process.hProcess, &exitCode)) {
            exitCode = 1;
        }
        result.exitCode = static_cast<int>(exitCode);
        ::CloseHandle(process.hProcess);
        ::CloseHandle(process.hThread);
        reader.join();
    }
    ::CloseHandle(readEnd);
    return result;
}

std::optional<std::string> environmentVariable(std::string_view name)
{
    const std::wstring wideName = widenUtf8(name);
    if (wideName.empty()) {
        return std::nullopt;
    }
    const DWORD needed = ::GetEnvironmentVariableW(wideName.c_str(), nullptr, 0);
    if (needed == 0) {
        return std::nullopt;
    }
    std::wstring buffer(needed, L'\0');
    const DWORD written = ::GetEnvironmentVariableW(wideName.c_str(), buffer.data(), needed);
    if (written == 0 || written >= needed) {
        return std::nullopt;
    }
    buffer.resize(written);
    return narrowUtf8(buffer);
}

std::filesystem::path executableDirectory()
{
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return {};
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::filesystem::path appDataDirectory()
{
    if (const auto appData = environmentVariable("APPDATA"); appData && !appData->empty()) {
        return std::filesystem::path(widenUtf8(*appData)) / L"GameScrcpy";
    }
    return {};
}

std::string executableName(std::string_view baseName)
{
    std::string out(baseName);
    out += ".exe";
    return out;
}

[[noreturn]] void terminateCurrentProcess(int exitCode) noexcept
{
    ::TerminateProcess(::GetCurrentProcess(), static_cast<UINT>(exitCode));
    ::ExitProcess(static_cast<UINT>(exitCode));
}

}
