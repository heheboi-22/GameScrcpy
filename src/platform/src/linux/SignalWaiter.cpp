#include "gs/platform/SignalWaiter.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <poll.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace gs::platform {

struct SignalWaiter::Impl {
    int wakeFd = -1;
    int timerFd = -1;
    std::optional<Microseconds> armedFor;
    int err = 0;

    Impl()
        : wakeFd(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC))
        , timerFd(::timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC))
    {
        if (wakeFd < 0 || timerFd < 0) {
            err = errno;
        }
    }

    ~Impl()
    {
        if (timerFd >= 0) {
            ::close(timerFd);
        }
        if (wakeFd >= 0) {
            ::close(wakeFd);
        }
    }
};

SignalWaiter::SignalWaiter() : m_impl(std::make_unique<Impl>()) {}
SignalWaiter::~SignalWaiter() = default;

bool SignalWaiter::valid() const noexcept
{
    return m_impl && m_impl->wakeFd >= 0 && m_impl->timerFd >= 0;
}

std::string SignalWaiter::lastError(const char* what) const
{
    const int code = m_impl ? m_impl->err : 0;
    return std::string(what) + " (errno " + std::to_string(code) + ")";
}

void SignalWaiter::wake() noexcept
{
    if (m_impl && m_impl->wakeFd >= 0) {
        const std::uint64_t one = 1;
        const auto written = ::write(m_impl->wakeFd, &one, sizeof(one));
        (void)written;
    }
}

bool SignalWaiter::wait(std::optional<Microseconds> deadline, Microseconds now) noexcept
{
    if (!valid()) {
        return false;
    }
    if (!deadline) {
        if (m_impl->armedFor) {
            itimerspec disarm{};
            ::timerfd_settime(m_impl->timerFd, 0, &disarm, nullptr);
            m_impl->armedFor.reset();
        }
    } else if (!m_impl->armedFor || *m_impl->armedFor != *deadline) {
        const auto deltaUs = std::max<std::int64_t>(1, (*deadline - now).count());
        itimerspec spec{};
        spec.it_value.tv_sec = static_cast<time_t>(deltaUs / 1'000'000);
        spec.it_value.tv_nsec = static_cast<long>((deltaUs % 1'000'000) * 1000);
        ::timerfd_settime(m_impl->timerFd, 0, &spec, nullptr);
        m_impl->armedFor = deadline;
    }

    pollfd fds[2]{};
    fds[0].fd = m_impl->wakeFd;
    fds[0].events = POLLIN;
    fds[1].fd = m_impl->timerFd;
    fds[1].events = POLLIN;

    int rc = 0;
    do {
        rc = ::poll(fds, 2, -1);
    } while (rc < 0 && errno == EINTR);

    if (rc < 0) {
        m_impl->err = errno;
        return false;
    }

    if ((fds[0].revents & POLLIN) != 0) {
        std::uint64_t val = 0;
        const auto n = ::read(m_impl->wakeFd, &val, sizeof(val));
        (void)n;
    }
    if ((fds[1].revents & POLLIN) != 0) {
        std::uint64_t expirations = 0;
        const auto n = ::read(m_impl->timerFd, &expirations, sizeof(expirations));
        (void)n;
        m_impl->armedFor.reset();
    }
    return true;
}

struct StackThread::Impl {
    pthread_t handle{};
    bool active = false;
    std::function<void()> fn;
    int err = 0;

    static void* entry(void* opaque)
    {
        auto* self = static_cast<Impl*>(opaque);
        if (self->fn) {
            self->fn();
        }
        return nullptr;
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
    if (!m_impl || m_impl->active) {
        return false;
    }
    m_impl->fn = std::move(entry);
    pthread_attr_t attr{};
    ::pthread_attr_init(&attr);
    const std::size_t minStack = static_cast<std::size_t>(PTHREAD_STACK_MIN);
    const std::size_t requested = std::max(stackBytes, minStack);
    ::pthread_attr_setstacksize(&attr, requested);
    const int rc = ::pthread_create(&m_impl->handle, &attr, &Impl::entry, m_impl.get());
    ::pthread_attr_destroy(&attr);
    if (rc != 0) {
        m_impl->err = rc;
        return false;
    }
    m_impl->active = true;
    return true;
}

bool StackThread::started() const noexcept
{
    return m_impl && m_impl->active;
}

void StackThread::join() noexcept
{
    if (m_impl && m_impl->active) {
        ::pthread_join(m_impl->handle, nullptr);
        m_impl->active = false;
    }
}

std::string StackThread::lastError(const char* what) const
{
    const int code = m_impl ? m_impl->err : 0;
    return std::string(what) + " (errno " + std::to_string(code) + ")";
}

}
