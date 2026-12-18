#pragma once

#include "Pipe.h"
#include "gs/scripthost/RemoteLogicHost.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace gs::scripthost::detail {

inline constexpr std::size_t kJobMemoryBytes = std::size_t{256} << 20;

class SandboxProcess
{
public:
    virtual ~SandboxProcess() = default;
    SandboxProcess(const SandboxProcess&) = delete;
    SandboxProcess& operator=(const SandboxProcess&) = delete;

    virtual void terminate() noexcept = 0;
    virtual bool waitForExit(std::chrono::milliseconds timeout, std::uint32_t& exitCode) noexcept = 0;
    [[nodiscard]] virtual std::uint32_t pid() const noexcept = 0;

protected:
    SandboxProcess() = default;
};

struct Launched {
    std::unique_ptr<SandboxProcess> process;
    PipeHandle toChild = kInvalidPipe;
    PipeHandle fromChild = kInvalidPipe;
    std::uint32_t id = 0;
    SandboxMode mode = SandboxMode::None;
    UiRestriction ui;
};

[[nodiscard]] std::optional<Launched> launch(const std::filesystem::path& program, SandboxMode mode,
                                             std::span<const std::string> extraArgs, std::string& problem);
void closeLaunched(Launched& launched) noexcept;

}
