#include "gs/platform/SignalWaiter.h"

#include <windows.h>

#include <algorithm>
#include <climits>
#include <process.h>

namespace gs::platform {

struct SignalWaiter::Impl {
    HANDLE wake = nullptr;
    HANDLE timer = nullptr;
    std::optional<Microseconds> armedFor;
    DWORD error = 0;

    Impl()
        : wake(::CreateEventW(nullptr, FALSE, FALSE, nullptr))
        , timer(::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS))
    {
        if (!timer) {
            timer = ::CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        }
        if (!wake || !timer) {
            error = ::GetLastError();
        }
    }

    ~Impl()
    {
        if (timer) {
            ::CancelWaitableTimer(timer);
            ::CloseHandle(timer);
        }
        if (wake) {
            ::CloseHandle(wake);
        }
    }
};

SignalWaiter::SignalWaiter() : m_impl(std::make_unique<Impl>()) {}
SignalWaiter::~SignalWaiter() = default;

bool SignalWaiter::valid() const noexcept
{
    return m_impl && m_impl->wake != nullptr && m_impl->timer != nullptr;
}

std::string SignalWaiter::lastError(const char* what) const
{
    const DWORD code = m_impl ? m_impl->error : 0;
    return std::string(what) + " (error " + std::to_string(code) + ")";
}

void SignalWaiter::wake() noexcept
{
    if (m_impl && m_impl->wake) {
        ::SetEvent(m_impl->wake);
    }
}

bool SignalWaiter::wait(std::optional<Microseconds> deadline, Microseconds now) noexcept
{
    if (!valid()) {
        return false;
    }
    if (!deadline) {
        if (m_impl->armedFor) {
            ::CancelWaitableTimer(m_impl->timer);
            m_impl->armedFor.reset();
        }
    } else if (!m_impl->armedFor || *m_impl->armedFor != *deadline) {
        LARGE_INTEGER when{};
        when.QuadPart = -std::max<LONGLONG>(1, static_cast<LONGLONG>((*deadline - now).count()) * 10);
        ::SetWaitableTimer(m_impl->timer, &when, 0, nullptr, nullptr, FALSE);
        m_impl->armedFor = deadline;
    }

    const HANDLE handles[] = {m_impl->wake, m_impl->timer};
    const DWORD result = ::WaitForMultipleObjects(static_cast<DWORD>(std::size(handles)), handles, FALSE, INFINITE);
    if (result == WAIT_OBJECT_0 + 1) {
        m_impl->armedFor.reset();
    }
    if (result == WAIT_FAILED) {
        m_impl->error = ::GetLastError();
        return false;
    }
    return true;
}

struct StackThread::Impl {
    HANDLE thread = nullptr;
    std::function<void()> fn;
    DWORD error = 0;

    static unsigned __stdcall entry(void* opaque)
    {
        auto* self = static_cast<Impl*>(opaque);
        if (self->fn) {
            self->fn();
        }
        return 0;
    }
};

StackThread::StackThread() : m_impl(std::make_unique<Impl>()) {}

StackThread::~StackThread()
{
    join();
}

StackThread::StackThread(StackThread&&) noexcept = default;
StackThread& StackThread::operator=(StackThread&&) noexcept = default;

bool StackThread::start(std::size_t stackBytes, std::function<void()> entry)
{
    if (!m_impl || m_impl->thread) {
        return false;
    }
    m_impl->fn = std::move(entry);
    const std::size_t reserve = std::min<std::size_t>(stackBytes, UINT_MAX);
    m_impl->thread = reinterpret_cast<HANDLE>(
        ::_beginthreadex(nullptr, static_cast<unsigned>(reserve), &Impl::entry, m_impl.get(),
                         STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    if (!m_impl->thread) {
        m_impl->error = ::GetLastError();
        return false;
    }
    return true;
}

bool StackThread::started() const noexcept
{
    return m_impl && m_impl->thread != nullptr;
}

void StackThread::join() noexcept
{
    if (m_impl && m_impl->thread) {
        ::WaitForSingleObject(m_impl->thread, INFINITE);
        ::CloseHandle(m_impl->thread);
        m_impl->thread = nullptr;
    }
}

std::string StackThread::lastError(const char* what) const
{
    const DWORD code = m_impl ? m_impl->error : 0;
    return std::string(what) + " (error " + std::to_string(code) + ")";
}

}
