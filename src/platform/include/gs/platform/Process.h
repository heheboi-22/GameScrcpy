#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace gs::platform {

struct ProcessResult {
    bool started = false;
    bool timedOut = false;
    bool cancelled = false;
    int exitCode = 0;
    std::uint32_t osError = 0;
};

struct ProcessCaptureResult {
    bool started = false;
    bool timedOut = false;
    int exitCode = 0;
    std::string output;
};

[[nodiscard]] ProcessResult runProcess(const std::filesystem::path& executable,
                                       std::span<const std::string> args,
                                       std::chrono::milliseconds timeout,
                                       const std::stop_token& stop);

[[nodiscard]] ProcessCaptureResult runProcessCapture(const std::filesystem::path& executable,
                                                     std::span<const std::string> args,
                                                     const std::filesystem::path& workingDirectory,
                                                     std::chrono::milliseconds timeout);

[[nodiscard]] std::optional<std::string> environmentVariable(std::string_view name);
[[nodiscard]] std::filesystem::path executableDirectory();
[[nodiscard]] std::filesystem::path appDataDirectory();
[[nodiscard]] std::string executableName(std::string_view baseName);
[[noreturn]] void terminateCurrentProcess(int exitCode) noexcept;

}
