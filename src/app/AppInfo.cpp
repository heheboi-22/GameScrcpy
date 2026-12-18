#include "AppInfo.h"

#include "ConnectionFlow.h"
#include "QtConversions.h"
#include "SponsorPrompt.h"

#include <gs/base/BuildInfo.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QtGlobal>

namespace gs::app {

namespace {

QVariantList readLicenses()
{
    QFile file(QStringLiteral(":/licenses/licenses.json"));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QJsonDocument::fromJson(file.readAll()).array().toVariantList();
}

}

AppInfo::AppInfo(QObject* parent)
    : QObject(parent)
{
}

QString AppInfo::version() const
{
    return toQString(gs::buildInfo().version);
}

QString AppInfo::revision() const
{
    return toQString(gs::buildInfo().revision);
}

QString AppInfo::date() const
{
    return toQString(gs::buildInfo().date);
}

QString AppInfo::build() const
{
#if defined(_MSC_VER)
    const QString compiler = QStringLiteral("MSVC %1.%2.%3")
        .arg(_MSC_VER / 100)
        .arg(_MSC_VER % 100)
        .arg(_MSC_FULL_VER % 100000);
#elif defined(__clang__)
    const QString compiler = QStringLiteral("Clang %1.%2.%3")
        .arg(__clang_major__)
        .arg(__clang_minor__)
        .arg(__clang_patchlevel__);
#elif defined(__GNUC__)
    const QString compiler = QStringLiteral("GCC %1.%2.%3")
        .arg(__GNUC__)
        .arg(__GNUC_MINOR__)
        .arg(__GNUC_PATCHLEVEL__);
#else
    const QString compiler = QStringLiteral("C++");
#endif
    return QStringLiteral("%1 · %2 · Qt %3")
        .arg(QStringLiteral(GS_BUILD_CONFIG), compiler, QString::fromLatin1(qVersion()));
}

QVariantList AppInfo::licenses() const
{
    static const QVariantList cached = readLicenses();
    return cached;
}

QString AppInfo::sponsorUrl() const
{
    return QString::fromLatin1(kSponsorUrl);
}

QString AppInfo::authorUrl() const
{
    return QStringLiteral("https://space.bilibili.com/14198451");
}

QString AppInfo::sourceUrl() const
{
    return QStringLiteral("https://github.com/NuoRan/GameScrcpy");
}

QString AppInfo::releasesUrl() const
{
    return QString::fromLatin1(kReinstallPage.data(), static_cast<qsizetype>(kReinstallPage.size()));
}

}
