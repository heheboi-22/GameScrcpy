// Windows named-pipe checks for McpServer.
#include "McpServerPlatform.h"

#include <QLocalSocket>

#include <array>
#include <string>

#include <windows.h>

namespace gs::app {

bool isMcpClientFromAnotherComputer(const QLocalSocket& socket)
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

bool isMcpPipeTaken(const QString& pipe)
{
    const std::wstring path = L"\\\\.\\pipe\\" + pipe.toStdWString();
    if (WaitNamedPipeW(path.c_str(), 1) != FALSE) {
        return true;
    }
    return GetLastError() == ERROR_SEM_TIMEOUT;
}

QString mcpCliExecutableName()
{
    return QStringLiteral("gs.exe");
}

}
