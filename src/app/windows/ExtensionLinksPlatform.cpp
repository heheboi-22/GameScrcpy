// Windows URI scheme registry, command-line, and named-pipe helpers for ExtensionLinks.
#include "ExtensionLinksPlatform.h"

#include "ExtensionLinks.h"

#include <QDir>
#include <QLocalSocket>

#include <array>
#include <cwchar>
#include <optional>
#include <string>

#include <windows.h>

#include <shellapi.h>

namespace gs::app {

namespace {

std::optional<QString> readDefault(HKEY root, const QString& key)
{
    const std::wstring path = key.toStdWString();
    DWORD size = 0;
    if (RegGetValueW(root, path.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS ||
        size == 0) {
        return std::nullopt;
    }
    std::wstring value(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, path.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, value.data(), &size) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    value.resize(std::wcslen(value.c_str()));
    return QString::fromStdWString(value);
}

bool writeValue(const QString& key, const wchar_t* name, const QString& value)
{
    const std::wstring path = key.toStdWString();
    HKEY opened = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr,
                        &opened, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    const std::wstring text = value.toStdWString();
    const LSTATUS status = RegSetValueExW(opened, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(text.c_str()),
                                          static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(opened);
    return status == ERROR_SUCCESS;
}

QString commandKey(const QString& classesKey)
{
    return classesKey + QStringLiteral("\\gamescrcpy\\shell\\open\\command");
}

}

QStringList splitPlatformCommandLine(const QString& commandLine)
{
    const std::wstring text = commandLine.toStdWString();
    int count = 0;
    wchar_t** const split = CommandLineToArgvW(text.c_str(), &count);
    if (split == nullptr) {
        return {};
    }
    QStringList arguments;
    for (int index = 1; index < count; ++index) {
        arguments.append(QString::fromWCharArray(split[index]));
    }
    LocalFree(split);
    return arguments;
}

bool isLinkClientFromAnotherComputer(const QLocalSocket& socket)
{
    const auto handle = reinterpret_cast<HANDLE>(socket.socketDescriptor());
    std::array<wchar_t, 256> client{};
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE ||
        GetNamedPipeClientComputerNameW(handle, client.data(), static_cast<ULONG>(client.size() * sizeof(wchar_t))) ==
            FALSE) {
        return false;
    }
    std::array<wchar_t, 256> own{};
    auto length = static_cast<DWORD>(own.size());
    if (GetComputerNameExW(ComputerNameNetBIOS, own.data(), &length) == FALSE) {
        return true;
    }
    return CompareStringOrdinal(client.data(), -1, own.data(), -1, TRUE) != CSTR_EQUAL;
}

void allowLinkForegroundTransfer()
{
    AllowSetForegroundWindow(ASFW_ANY);
}

QString ownCommandLine()
{
    return QString::fromWCharArray(GetCommandLineW());
}

SchemeRegistration schemeRegistration(const QString& classesKey, const QString& program)
{
    const std::optional<QString> command = readDefault(HKEY_CURRENT_USER, commandKey(classesKey));
    if (!command) {
        return SchemeRegistration::None;
    }
    return command->compare(schemeCommand(program), Qt::CaseInsensitive) == 0 ? SchemeRegistration::This
                                                                              : SchemeRegistration::Other;
}

SchemeRegistration sharedSchemeRegistration(const QString& classesKey, const QString& program)
{
    const std::optional<QString> command = readDefault(HKEY_LOCAL_MACHINE, commandKey(classesKey));
    if (!command) {
        return SchemeRegistration::None;
    }
    return command->compare(schemeCommand(program), Qt::CaseInsensitive) == 0 ? SchemeRegistration::This
                                                                              : SchemeRegistration::Other;
}

bool registerScheme(const QString& classesKey, const QString& program)
{
    const QString base = classesKey + QStringLiteral("\\gamescrcpy");
    return writeValue(base, nullptr, QStringLiteral("URL:GameScrcpy")) &&
           writeValue(base, L"URL Protocol", QString()) &&
           writeValue(base + QStringLiteral("\\DefaultIcon"), nullptr,
                      QStringLiteral("\"") + QDir::toNativeSeparators(program) + QStringLiteral("\",0")) &&
           writeValue(commandKey(classesKey), nullptr, schemeCommand(program));
}

bool unregisterScheme(const QString& classesKey, const QString& program)
{
    if (schemeRegistration(classesKey, program) != SchemeRegistration::This) {
        return false;
    }
    const std::wstring base = (classesKey + QStringLiteral("\\gamescrcpy")).toStdWString();
    RegDeleteTreeW(HKEY_CURRENT_USER, base.c_str());
    RegDeleteKeyW(HKEY_CURRENT_USER, base.c_str());
    return schemeRegistration(classesKey, program) == SchemeRegistration::None;
}

}
