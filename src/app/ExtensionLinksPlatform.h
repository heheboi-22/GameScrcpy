// Platform helpers for URI scheme registration and command-line parsing in ExtensionLinks.
#pragma once

#include <QString>
#include <QStringList>

class QLocalSocket;

namespace gs::app {

[[nodiscard]] QStringList splitPlatformCommandLine(const QString& commandLine);
[[nodiscard]] bool isLinkClientFromAnotherComputer(const QLocalSocket& socket);
void allowLinkForegroundTransfer();

}
