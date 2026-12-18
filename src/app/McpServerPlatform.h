// Platform IPC pipe ownership and remote-peer checks for McpServer.
#pragma once

#include <QString>

class QLocalSocket;

namespace gs::app {

[[nodiscard]] bool isMcpClientFromAnotherComputer(const QLocalSocket& socket);
[[nodiscard]] bool isMcpPipeTaken(const QString& pipe);
[[nodiscard]] QString mcpCliExecutableName();

}
