#include "HostProcess.h"

#include "Container.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gs::exthost::detail {

namespace {

constexpr std::array<DWORD, 3> kSessionEndExits{0xC000013AUL, 0x40010004UL, 0xC0000142UL};
constexpr std::array<std::wstring_view, 14> kContainedVariables{
    L"ComSpec",          L"LOCALAPPDATA",          L"NUMBER_OF_PROCESSORS", L"OS",
    L"PATHEXT",          L"PROCESSOR_ARCHITECTURE", L"PROCESSOR_IDENTIFIER", L"PROCESSOR_LEVEL",
    L"PROCESSOR_REVISION", L"SystemDrive",         L"SystemRoot",           L"TEMP",
    L"TMP",              L"windir"};

HANDLE toWinHandle(IpcHandle handle) noexcept
{
    return validHandle(handle) ? reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(handle)) : nullptr;
}

IpcHandle fromWinHandle(HANDLE handle) noexcept
{
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        return kInvalidHandle;
    }
    return static_cast<IpcHandle>(reinterpret_cast<std::uintptr_t>(handle));
}

std::wstring widenAscii(std::string_view text)
{
    return std::wstring(text.begin(), text.end());
}

std::wstring containedEnvironment()
{
    std::vector<std::wstring> entries;
    for (const std::wstring_view name : kContainedVariables) {
        std::array<wchar_t, 1024> value{};
        const std::wstring key(name);
        const DWORD size = GetEnvironmentVariableW(key.c_str(), value.data(), static_cast<DWORD>(value.size()));
        if (size > 0 && size < value.size()) {
            entries.push_back(key + L"=" + std::wstring(value.data(), size));
        }
    }
    if (const std::wstring system = systemFolder(); !system.empty()) {
        entries.push_back(L"Path=" + system);
    }
    std::ranges::sort(entries, [](const std::wstring& left, const std::wstring& right) {
        return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                    static_cast<int>(right.size()), TRUE) == CSTR_LESS_THAN;
    });
    std::wstring block;
    for (const std::wstring& entry : entries) {
        block += entry;
        block += L'\0';
    }
    block += L'\0';
    return block;
}

std::wstring quoted(const std::filesystem::path& path)
{
    std::wstring text = path.wstring();
    while (!text.empty() && (text.back() == L'\\' || text.back() == L'/')) {
        text.pop_back();
    }
    return L"\"" + text + L"\"";
}

HANDLE sharedJob()
{
    static const HANDLE job = [] {
        const HANDLE made = CreateJobObjectW(nullptr, nullptr);
        if (made != nullptr) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags =
                JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
            SetInformationJobObject(made, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        }
        return made;
    }();
    return job;
}

}

struct HostProcess::Impl {
    HANDLE process = nullptr;
    HANDLE job = nullptr;
};

HostProcess::HostProcess(Impl* impl) noexcept
    : m_impl(impl)
{
}

HostProcess::~HostProcess()
{
    close();
}

HostProcess::HostProcess(HostProcess&& other) noexcept
    : m_impl(std::exchange(other.m_impl, nullptr))
{
}

HostProcess& HostProcess::operator=(HostProcess&& other) noexcept
{
    if (this != &other) {
        close();
        m_impl = std::exchange(other.m_impl, nullptr);
    }
    return *this;
}

std::optional<HostProcess> HostProcess::launch(const HostedOptions& options, Channel& channel, std::string& problem)
{
    const std::vector<IpcHandle> sources = channel.childHandles();
    std::vector<HANDLE> copies(sources.size(), nullptr);
    bool made = true;
    for (std::size_t index = 0; index < sources.size() && made; ++index) {
        made = DuplicateHandle(GetCurrentProcess(), toWinHandle(sources[index]), GetCurrentProcess(), &copies[index], 0,
                               TRUE, DUPLICATE_SAME_ACCESS) != FALSE;
    }
    std::vector<IpcHandle> copyHandles;
    copyHandles.reserve(copies.size());
    for (const HANDLE copy : copies) {
        copyHandles.push_back(fromWinHandle(copy));
    }
    const std::wstring handleArg = widenAscii(formatHandles(copyHandles));

    if (!options.container.empty()) {
        const PSID sid = containerSid(options.container, problem);
        if (sid == nullptr || !openToContainers(options.program, problem) ||
            !openToContainer(options.readable.empty() ? options.dll.parent_path() : options.readable, options.dll, sid,
                             problem)) {
            for (const HANDLE copy : copies) {
                if (copy != nullptr) {
                    CloseHandle(copy);
                }
            }
            return std::nullopt;
        }
        PROCESS_INFORMATION started{};
        DWORD error = made ? ERROR_SUCCESS : GetLastError();
        if (made) {
            std::wstring command =
                L"\"" + options.program.wstring() + L"\" --channel " + handleArg + L" --sandbox restricted";
            SIZE_T size = 0;
            InitializeProcThreadAttributeList(nullptr, 2, 0, &size);
            std::vector<std::byte> storage(size);
            auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
            SECURITY_CAPABILITIES capabilities{};
            capabilities.AppContainerSid = sid;
            made = InitializeProcThreadAttributeList(attributes, 2, 0, &size) != FALSE;
            if (made) {
                made = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, copies.data(),
                                                 sizeof(HANDLE) * copies.size(), nullptr, nullptr) != FALSE &&
                       UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                                 &capabilities, sizeof(capabilities), nullptr, nullptr) != FALSE;
                if (made) {
                    STARTUPINFOEXW startup{};
                    startup.StartupInfo.cb = sizeof(startup);
                    startup.lpAttributeList = attributes;
                    const std::wstring folder = systemFolder();
                    std::wstring environment = containedEnvironment();
                    made = CreateProcessW(options.program.c_str(), command.data(), nullptr, nullptr, TRUE,
                                          EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW |
                                              CREATE_UNICODE_ENVIRONMENT,
                                          environment.data(), folder.empty() ? nullptr : folder.c_str(),
                                          &startup.StartupInfo, &started) != FALSE;
                }
                error = made ? ERROR_SUCCESS : GetLastError();
                DeleteProcThreadAttributeList(attributes);
            } else {
                error = GetLastError();
            }
        }
        for (const HANDLE copy : copies) {
            if (copy != nullptr) {
                CloseHandle(copy);
            }
        }
        if (!made) {
            problem = "gs-exthost.exe could not be started in the extension's AppContainer (error " +
                      std::to_string(error) + ")";
            return std::nullopt;
        }
        HANDLE job = containerJob(true);
        bool placed = job != nullptr && AssignProcessToJobObject(job, started.hProcess) != FALSE;
        DWORD placing = placed ? ERROR_SUCCESS : GetLastError();
        if (!placed && placing == ERROR_INVALID_PARAMETER) {
            if (job != nullptr) {
                CloseHandle(job);
            }
            job = containerJob(false);
            placed = job != nullptr && AssignProcessToJobObject(job, started.hProcess) != FALSE;
            placing = placed ? ERROR_SUCCESS : GetLastError();
        }
        if (!placed) {
            problem = "gs-exthost.exe could not be put in the job of the extension's AppContainer (error " +
                      std::to_string(placing) + ")";
            TerminateProcess(started.hProcess, kStoppedExit);
            CloseHandle(started.hThread);
            CloseHandle(started.hProcess);
            if (job != nullptr) {
                CloseHandle(job);
            }
            return std::nullopt;
        }
        ResumeThread(started.hThread);
        CloseHandle(started.hThread);
        return HostProcess(new Impl{started.hProcess, job});
    }

    PROCESS_INFORMATION started{};
    DWORD error = made ? ERROR_SUCCESS : GetLastError();
    if (made) {
        std::wstring command = L"\"" + options.program.wstring() + L"\" --channel " + handleArg + L" --parent " +
                               std::to_wstring(GetCurrentProcessId());
        if (!options.crashes.empty()) {
            command += L" --crashes " + quoted(options.crashes) + L" --log " + quoted(options.logFile);
        }
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<std::byte> storage(size);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        made = InitializeProcThreadAttributeList(attributes, 1, 0, &size) != FALSE;
        if (made) {
            made = UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, copies.data(),
                                             sizeof(HANDLE) * copies.size(), nullptr, nullptr) != FALSE;
            if (made) {
                STARTUPINFOEXW startup{};
                startup.StartupInfo.cb = sizeof(startup);
                startup.lpAttributeList = attributes;
                const std::wstring folder = options.program.parent_path().wstring();
                made = CreateProcessW(options.program.c_str(), command.data(), nullptr, nullptr, TRUE,
                                      EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
                                      folder.empty() ? nullptr : folder.c_str(), &startup.StartupInfo,
                                      &started) != FALSE;
            }
            error = made ? ERROR_SUCCESS : GetLastError();
            DeleteProcThreadAttributeList(attributes);
        }
    }
    for (const HANDLE copy : copies) {
        if (copy != nullptr) {
            CloseHandle(copy);
        }
    }
    if (!made) {
        problem = "gs-exthost.exe could not be started (error " + std::to_string(error) + ")";
        return std::nullopt;
    }
    if (const HANDLE job = sharedJob(); job != nullptr) {
        AssignProcessToJobObject(job, started.hProcess);
    }
    ResumeThread(started.hThread);
    CloseHandle(started.hThread);
    return HostProcess(new Impl{started.hProcess, nullptr});
}

bool HostProcess::valid() const noexcept
{
    return m_impl != nullptr && m_impl->process != nullptr;
}

IpcHandle HostProcess::waitHandle() const noexcept
{
    return m_impl != nullptr ? fromWinHandle(m_impl->process) : kInvalidHandle;
}

IpcHandle HostProcess::peerHandle() const noexcept
{
    return waitHandle();
}

void HostProcess::terminate() noexcept
{
    if (m_impl != nullptr && m_impl->process != nullptr) {
        TerminateProcess(m_impl->process, kStoppedExit);
    }
}

bool HostProcess::waitForExit(std::chrono::milliseconds timeout) noexcept
{
    if (m_impl == nullptr || m_impl->process == nullptr) {
        return true;
    }
    const DWORD ms = static_cast<DWORD>(std::max<std::int64_t>(timeout.count(), 0));
    return WaitForSingleObject(m_impl->process, ms) == WAIT_OBJECT_0;
}

std::uint32_t HostProcess::exitCode() noexcept
{
    if (m_impl == nullptr || m_impl->process == nullptr) {
        return 0;
    }
    DWORD code = 0;
    if (GetExitCodeProcess(m_impl->process, &code) == FALSE) {
        return 0;
    }
    return static_cast<std::uint32_t>(code);
}

void HostProcess::close() noexcept
{
    if (m_impl != nullptr) {
        if (m_impl->process != nullptr) {
            CloseHandle(m_impl->process);
        }
        if (m_impl->job != nullptr) {
            CloseHandle(m_impl->job);
        }
        delete m_impl;
        m_impl = nullptr;
    }
}

bool HostProcess::isSessionEndExit(std::uint32_t code) noexcept
{
    return std::ranges::find(kSessionEndExits, static_cast<DWORD>(code)) != kSessionEndExits.end();
}

ParentWatch::~ParentWatch()
{
    close();
}

ParentWatch::ParentWatch(ParentWatch&& other) noexcept
    : m_handle(std::exchange(other.m_handle, kInvalidHandle))
{
}

ParentWatch& ParentWatch::operator=(ParentWatch&& other) noexcept
{
    if (this != &other) {
        close();
        m_handle = std::exchange(other.m_handle, kInvalidHandle);
    }
    return *this;
}

ParentWatch ParentWatch::open(std::uint64_t parentId) noexcept
{
    if (parentId == 0) {
        return {};
    }
    return ParentWatch(fromWinHandle(OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parentId))));
}

void ParentWatch::close() noexcept
{
    closeHandle(m_handle);
}

void prepareServerProcess() noexcept
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
}

}
