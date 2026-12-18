// Linux URI scheme and command-line helpers for ExtensionLinks.
#include "ExtensionLinksPlatform.h"

#include "ExtensionLinks.h"

#include <QCoreApplication>
#include <QProcess>

namespace gs::app {

QStringList splitPlatformCommandLine(const QString& commandLine)
{
    QStringList parts = QProcess::splitCommand(commandLine);
    if (!parts.isEmpty()) {
        parts.removeFirst();
    }
    return parts;
}

bool isLinkClientFromAnotherComputer(const QLocalSocket&)
{
    return false;
}

void allowLinkForegroundTransfer() {}

QString ownCommandLine()
{
    if (QCoreApplication::instance() == nullptr) {
        return {};
    }
    return QCoreApplication::arguments().join(QLatin1Char(' '));
}

SchemeRegistration schemeRegistration(const QString&, const QString&)
{
    return SchemeRegistration::None;
}

SchemeRegistration sharedSchemeRegistration(const QString&, const QString&)
{
    return SchemeRegistration::None;
}

bool registerScheme(const QString&, const QString&)
{
    return false;
}

bool unregisterScheme(const QString&, const QString&)
{
    return false;
}

}
