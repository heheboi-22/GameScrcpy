#include "gs/adb/ServerLauncher.h"

#include "HostProtocol.h"

#include "gs/platform/Process.h"

#include <array>
#include <format>
#include <stop_token>
#include <string>

namespace gs::adb {

namespace {

AdbResult<int> checkVersion(int version)
{
    if (version < AdbClient::kMinimumServerVersion) {
        return detail::failure(AdbErrorKind::ServerTooOld,
                               std::format("adb server version {} is older than the required {}", version,
                                           AdbClient::kMinimumServerVersion));
    }
    return version;
}

AdbResult<void> startServer(const std::filesystem::path& adbExecutable, std::uint16_t port,
                            std::chrono::milliseconds timeout, const std::stop_token& stop)
{
    const std::array<std::string, 3> args = {"-P", std::to_string(port), "start-server"};
    const platform::ProcessResult result = platform::runProcess(adbExecutable, args, timeout, stop);
    if (!result.started) {
        return detail::failure(AdbErrorKind::LaunchFailed,
                               std::format("cannot run the bundled adb (error {})", result.osError));
    }
    if (result.cancelled) {
        return detail::failure(AdbErrorKind::Io, "adb start-server was cancelled");
    }
    if (result.timedOut) {
        return detail::failure(AdbErrorKind::LaunchFailed, "adb start-server did not finish in time");
    }
    if (result.exitCode != 0) {
        return detail::failure(AdbErrorKind::LaunchFailed,
                               std::format("adb start-server exited with {}", result.exitCode));
    }
    return {};
}

}

AdbResult<int> ensureServer(const AdbClient& client, const std::filesystem::path& adbExecutable,
                            std::chrono::milliseconds timeout, const std::stop_token& stop)
{
    AdbResult<int> running = client.serverVersion(stop);
    if (running) {
        return checkVersion(*running);
    }
    if (running.error().kind != AdbErrorKind::ServerUnavailable) {
        return running;
    }
    if (stop.stop_requested()) {
        return detail::failure(AdbErrorKind::Io, "starting the adb server was cancelled");
    }
    if (AdbResult<void> started = startServer(adbExecutable, client.port(), timeout, stop); !started) {
        return makeUnexpected(std::move(started.error()));
    }
    AdbResult<int> version = client.serverVersion(stop);
    if (!version) {
        return version;
    }
    return checkVersion(*version);
}

}
