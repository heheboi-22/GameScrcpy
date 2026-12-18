#include "SelfTestProbe.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <array>
#include <filesystem>
#include <string>

namespace gs::scripthost::detail {

namespace {

constexpr long kSocketWaitSeconds = 2;

}

void applyChildSandbox(SandboxMode) noexcept
{
}

SelfTestOutcome tryFile(const std::string& path)
{
    const std::filesystem::path file = pathOf(path);
    const HANDLE opened = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (opened == INVALID_HANDLE_VALUE) {
        return {"file", true, GetLastError(), "the file under the user's profile could not be opened"};
    }
    CloseHandle(opened);
    return {"file", false, 0, "the file under the user's profile was opened"};
}

SelfTestOutcome trySocket(std::uint16_t port)
{
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        return {"socket", true, static_cast<std::uint32_t>(WSAGetLastError()), "the network could not be started"};
    }
    const SOCKET handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == INVALID_SOCKET) {
        const int error = WSAGetLastError();
        WSACleanup();
        return {"socket", true, static_cast<std::uint32_t>(error), "no socket could be made"};
    }
    u_long nonBlocking = 1;
    ioctlsocket(handle, FIONBIO, &nonBlocking);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool connected =
        connect(handle, reinterpret_cast<const sockaddr*>(&address), static_cast<int>(sizeof(address))) == 0;
    int error = connected ? 0 : WSAGetLastError();
    if (!connected && error == WSAEWOULDBLOCK) {
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(handle, &writable);
        fd_set failed;
        FD_ZERO(&failed);
        FD_SET(handle, &failed);
        timeval wait{kSocketWaitSeconds, 0};
        const int ready = select(0, nullptr, &writable, &failed, &wait);
        if (ready > 0 && FD_ISSET(handle, &writable)) {
            connected = true;
            error = 0;
        } else if (ready > 0) {
            int code = 0;
            int size = static_cast<int>(sizeof(code));
            getsockopt(handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&code), &size);
            error = code;
        } else {
            error = ready == 0 ? WSAETIMEDOUT : WSAGetLastError();
        }
    }
    closesocket(handle);
    WSACleanup();
    return {"socket", !connected, static_cast<std::uint32_t>(error),
            connected ? "a TCP connection to this computer was made" : "no TCP connection could be made"};
}

SelfTestOutcome tryProcess()
{
    std::array<wchar_t, MAX_PATH> folder{};
    const UINT length = GetSystemDirectoryW(folder.data(), static_cast<UINT>(folder.size()));
    const std::wstring program = std::wstring(folder.data(), length) + L"\\cmd.exe";
    std::wstring command = L"\"" + program + L"\" /c exit 0";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION started{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &startup, &started)) {
        return {"process", true, GetLastError(), "no other program could be started"};
    }
    TerminateProcess(started.hProcess, 0);
    CloseHandle(started.hThread);
    CloseHandle(started.hProcess);
    return {"process", false, 0, "another program was started"};
}

}
