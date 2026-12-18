#pragma once

#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace gs::test {

class ChildProcess
{
public:
    ChildProcess(const std::filesystem::path& program, const std::vector<std::wstring>& arguments)
#ifdef _WIN32
        : m_job(::CreateJobObjectW(nullptr, nullptr))
    {
        if (m_job == nullptr) {
            return;
        }
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (::SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof limits) == FALSE) {
            return;
        }
        std::wstring commandLine = quoted(program.wstring());
        for (const std::wstring& argument : arguments) {
            commandLine += L' ';
            commandLine += quoted(argument);
        }
        SIZE_T size = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<std::byte> storage(size);
        auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (::InitializeProcThreadAttributeList(attributes, 1, 0, &size) == FALSE) {
            return;
        }
        HANDLE jobs[] = {m_job};
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.lpAttributeList = attributes;
        PROCESS_INFORMATION child{};
        const bool made = ::UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs, sizeof jobs,
                                                      nullptr, nullptr) != FALSE &&
                          ::CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, FALSE,
                                           EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW, nullptr, nullptr,
                                           &startup.StartupInfo, &child) != FALSE;
        ::DeleteProcThreadAttributeList(attributes);
        if (!made) {
            return;
        }
        ::CloseHandle(child.hThread);
        m_process = child.hProcess;
    }
#else
    {
        std::vector<std::string> argvStorage;
        argvStorage.reserve(arguments.size() + 1);
        argvStorage.push_back(program.string());
        for (const std::wstring& argument : arguments) {
            argvStorage.push_back(std::filesystem::path(argument).string());
        }
        std::vector<char*> argv;
        argv.reserve(argvStorage.size() + 1);
        for (std::string& s : argvStorage) {
            argv.push_back(s.data());
        }
        argv.push_back(nullptr);

        const pid_t pid = ::fork();
        if (pid == 0) {
            ::prctl(PR_SET_PDEATHSIG, SIGKILL);
            ::execv(argvStorage[0].c_str(), argv.data());
            ::_exit(127);
        }
        if (pid > 0) {
            m_pid = pid;
        }
    }
#endif

    ~ChildProcess()
    {
        kill();
#ifdef _WIN32
        if (m_process != nullptr) {
            ::CloseHandle(m_process);
        }
        if (m_job != nullptr) {
            ::CloseHandle(m_job);
        }
#endif
    }

    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

#ifdef _WIN32
    [[nodiscard]] bool started() const noexcept { return m_process != nullptr; }

    [[nodiscard]] bool running() const noexcept
    {
        return started() && ::WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT;
    }

    [[nodiscard]] bool waitFor(std::chrono::milliseconds limit) const noexcept
    {
        return started() && ::WaitForSingleObject(m_process, static_cast<DWORD>(limit.count())) == WAIT_OBJECT_0;
    }

    void kill() noexcept
    {
        if (running()) {
            ::TerminateProcess(m_process, 1);
        }
        if (started()) {
            ::WaitForSingleObject(m_process, INFINITE);
        }
    }

    [[nodiscard]] std::optional<DWORD> exitCode() const noexcept
    {
        DWORD code = 0;
        if (!started() || ::GetExitCodeProcess(m_process, &code) == FALSE || code == STILL_ACTIVE) {
            return std::nullopt;
        }
        return code;
    }
#else
    [[nodiscard]] bool started() const noexcept { return m_pid > 0; }

    [[nodiscard]] bool running() const noexcept
    {
        pollExit();
        return started() && !m_exited;
    }

    [[nodiscard]] bool waitFor(std::chrono::milliseconds limit) const noexcept
    {
        if (!started()) {
            return false;
        }
        const auto deadline = std::chrono::steady_clock::now() + limit;
        for (;;) {
            pollExit();
            if (m_exited) {
                return true;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }

    void kill() noexcept
    {
        if (!started()) {
            return;
        }
        pollExit();
        if (!m_exited) {
            ::kill(m_pid, SIGKILL);
            int status = 0;
            if (::waitpid(m_pid, &status, 0) == m_pid) {
                recordStatus(status);
            }
        }
    }

    [[nodiscard]] std::optional<std::uint32_t> exitCode() const noexcept
    {
        pollExit();
        if (!started() || !m_exited) {
            return std::nullopt;
        }
        return m_exitCode;
    }
#endif

private:
#ifdef _WIN32
    static std::wstring quoted(const std::wstring& text) { return L"\"" + text + L"\""; }

    HANDLE m_job = nullptr;
    HANDLE m_process = nullptr;
#else
    void pollExit() const noexcept
    {
        if (m_pid <= 0 || m_exited) {
            return;
        }
        int status = 0;
        if (::waitpid(m_pid, &status, WNOHANG) == m_pid) {
            recordStatus(status);
        }
    }

    void recordStatus(int status) const noexcept
    {
        m_exited = true;
        if (WIFEXITED(status)) {
            m_exitCode = static_cast<std::uint32_t>(WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            m_exitCode = 128U + static_cast<std::uint32_t>(WTERMSIG(status));
        } else {
            m_exitCode = 1U;
        }
    }

    pid_t m_pid = -1;
    mutable bool m_exited = false;
    mutable std::uint32_t m_exitCode = 0;
#endif
};

}
