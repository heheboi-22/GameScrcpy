// Linux Unix-domain socket checks for McpServer.
#include "McpServerPlatform.h"

#include <QLocalSocket>

namespace gs::app {

bool isMcpClientFromAnotherComputer(const QLocalSocket&)
{
    return false;
}

bool isMcpPipeTaken(const QString& pipe)
{
    QLocalSocket probe;
    probe.connectToServer(pipe, QIODevice::ReadWrite);
    const bool taken = probe.waitForConnected(20);
    if (taken) {
        probe.disconnectFromServer();
    }
    return taken;
}

QString mcpCliExecutableName()
{
    return QStringLiteral("gs");
}

}
