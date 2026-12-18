#pragma once

#include "gs/base/Clock.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace gs::platform {

class SignalWaiter {
public:
    SignalWaiter();
    ~SignalWaiter();

    SignalWaiter(const SignalWaiter&) = delete;
    SignalWaiter& operator=(const SignalWaiter&) = delete;

    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] std::string lastError(const char* what) const;

    void wake() noexcept;
    [[nodiscard]] bool wait(std::optional<Microseconds> deadline, Microseconds now) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

class StackThread {
public:
    StackThread();
    ~StackThread();

    StackThread(StackThread&&) noexcept;
    StackThread& operator=(StackThread&&) noexcept;

    StackThread(const StackThread&) = delete;
    StackThread& operator=(const StackThread&) = delete;

    [[nodiscard]] bool start(std::size_t stackBytes, std::function<void()> entry);
    [[nodiscard]] bool started() const noexcept;
    void join() noexcept;
    [[nodiscard]] std::string lastError(const char* what) const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}
