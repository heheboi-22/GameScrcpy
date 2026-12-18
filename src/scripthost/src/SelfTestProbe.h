#pragma once

#include "Wire.h"
#include "gs/scripthost/RemoteLogicHost.h"

#include <cstdint>
#include <string>

namespace gs::scripthost::detail {

void applyChildSandbox(SandboxMode mode) noexcept;
[[nodiscard]] SelfTestOutcome tryFile(const std::string& path);
[[nodiscard]] SelfTestOutcome trySocket(std::uint16_t port);
[[nodiscard]] SelfTestOutcome tryProcess();

}
