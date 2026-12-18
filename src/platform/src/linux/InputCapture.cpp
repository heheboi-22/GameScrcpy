// Linux input capture worker thread (task queue, wakeup timer, and SDL3 gamepad hook point).

#include "gs/platform/InputCapture.h"
#include "gs/platform/Thread.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

namespace gs::platform {

struct InputCapture::Impl {
    InputHandler& handler;
    Microseconds pollInterval;
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<std::function<void()>> tasks;
    std::atomic<bool> stop{false};
    std::atomic<bool> started{false};
    std::atomic<bool> waiting{false};
    std::string problem;
    std::thread thread;

    Impl(InputHandler& h, Microseconds interval)
        : handler(h)
        , pollInterval(interval)
    {
        thread = std::thread([this] { run(); });
        started.store(true, std::memory_order_release);
    }

    ~Impl()
    {
        stop.store(true, std::memory_order_release);
        cv.notify_all();
        if (thread.joinable())
            thread.join();
    }

    void run()
    {
        setCurrentThreadName("gs-input");
        while (!stop.load(std::memory_order_acquire)) {
            std::deque<std::function<void()>> pending;
            {
                std::unique_lock lock(mutex);
                if (tasks.empty()) {
                    const auto next = handler.nextWakeup();
                    waiting.store(true, std::memory_order_release);
                    if (next) {
                        const auto nowUs = InputCapture::now();
                        const auto delta = (*next > nowUs) ? (*next - nowUs) : Microseconds{0};
                        const auto waitFor = delta < pollInterval ? delta : pollInterval;
                        cv.wait_for(lock, waitFor, [this] {
                            return stop.load(std::memory_order_acquire) || !tasks.empty();
                        });
                    } else {
                        cv.wait_for(lock, pollInterval, [this] {
                            return stop.load(std::memory_order_acquire) || !tasks.empty();
                        });
                    }
                    waiting.store(false, std::memory_order_release);
                }
                pending.swap(tasks);
            }
            if (stop.load(std::memory_order_acquire))
                break;
            for (auto& task : pending) {
                if (task)
                    task();
            }
            const auto nowUs = InputCapture::now();
            if (const auto next = handler.nextWakeup(); next && *next <= nowUs) {
                handler.wake(nowUs);
            }
        }
    }
};

InputCapture::InputCapture(InputHandler& handler, Microseconds pollInterval)
    : m_impl(std::make_unique<Impl>(handler, pollInterval))
{
}

InputCapture::~InputCapture() = default;

bool InputCapture::started() const noexcept
{
    return m_impl && m_impl->started.load(std::memory_order_acquire);
}

std::string InputCapture::problem() const
{
    return m_impl ? m_impl->problem : std::string{};
}

Microseconds InputCapture::now() noexcept
{
    return SteadyClock{}.now();
}

void InputCapture::post(std::function<void()> task)
{
    if (!m_impl)
        return;
    {
        std::lock_guard lock(m_impl->mutex);
        m_impl->tasks.push_back(std::move(task));
    }
    m_impl->cv.notify_one();
}

void InputCapture::feedKey(const RawKey& raw, Microseconds now)
{
    if (!m_impl)
        return;
    post([impl = m_impl.get(), raw, now] { impl->handler.key(raw, now); });
}

void InputCapture::feedMouse(const RawMouse& report, Microseconds now)
{
    if (!m_impl)
        return;
    post([impl = m_impl.get(), report, now] { impl->handler.mouse(report, now); });
}

void InputCapture::setCaptureTarget(std::uintptr_t /*window*/)
{
}

void InputCapture::rumble(std::uint16_t /*low*/, std::uint16_t /*high*/, std::uint32_t /*durationMs*/)
{
}

void InputCapture::rumbleTriggers(std::uint16_t /*left*/, std::uint16_t /*right*/, std::uint32_t /*durationMs*/)
{
}

bool InputCapture::waitingToWake() const noexcept
{
    return m_impl && m_impl->waiting.load(std::memory_order_acquire);
}

}
