// Windows implementation of CompanionLan sockets, default route lookup, and dnsapi mDNS announcements.
#include "CompanionLanPlatform.h"

#include "CompanionLan.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include <gs/base/Log.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <climits>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace gs::app {

namespace {

using namespace std::chrono_literals;

constexpr std::string_view kLog = "companion";
constexpr std::chrono::milliseconds kDrainTimeout = 2s;

bool ensureWinsock() noexcept
{
    static const bool ready = [] {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
}

struct MdnsInstance {
    LPWSTR instanceName;
    LPWSTR hostName;
    DWORD* ip4Address;
    void* ip6Address;
    WORD port;
    WORD priority;
    WORD weight;
    DWORD propertyCount;
    PWSTR* keys;
    PWSTR* values;
    DWORD interfaceIndex;
};

using MdnsComplete = void(WINAPI*)(DWORD status, PVOID context, MdnsInstance* instance);

struct MdnsRequest {
    ULONG version;
    ULONG interfaceIndex;
    MdnsInstance* instance;
    MdnsComplete completed;
    PVOID context;
    HANDLE credentials;
    BOOL unicastEnabled;
};

using MdnsConstruct = MdnsInstance*(WINAPI*)(PCWSTR name, PCWSTR host, DWORD* ip4, void* ip6, WORD port,
                                             WORD priority, WORD weight, DWORD count, PCWSTR* keys, PCWSTR* values);
using MdnsRegister = DWORD(WINAPI*)(MdnsRequest* request, void* cancel);
using MdnsFree = void(WINAPI*)(MdnsInstance* instance);

constexpr ULONG kMdnsRequestVersion = 1;
constexpr DWORD kMdnsPending = 9506;

std::atomic<MdnsFree> g_mdnsFree{nullptr};

void WINAPI mdnsCompleted(DWORD status, PVOID, MdnsInstance* instance)
{
    if (instance != nullptr) {
        if (const MdnsFree release = g_mdnsFree.load()) {
            release(instance);
        }
    }
    if (status != ERROR_SUCCESS) {
        log::info(kLog, "an mDNS announcement for the companion finished with status {}", status);
    }
}

std::wstring widened(std::string_view ascii)
{
    return {ascii.begin(), ascii.end()};
}

std::wstring dnsHostName()
{
    std::array<wchar_t, 256> name{};
    DWORD size = static_cast<DWORD>(name.size());
    if (GetComputerNameExW(ComputerNameDnsHostname, name.data(), &size) == FALSE || size == 0) {
        return L"gamescrcpy.local";
    }
    return std::wstring(name.data(), size) + L".local";
}

class WindowsAnnouncer final : public LanAnnouncer
{
public:
    WindowsAnnouncer()
    {
        HMODULE dns = LoadLibraryExW(L"dnsapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (dns == nullptr) {
            m_problem = "this Windows has no mDNS service, so the phone finds this computer only by the address it "
                        "saw before";
            log::warning(kLog, "{}", m_problem);
            return;
        }
        m_construct = reinterpret_cast<MdnsConstruct>(
            reinterpret_cast<void*>(GetProcAddress(dns, "DnsServiceConstructInstance")));
        m_register = reinterpret_cast<MdnsRegister>(
            reinterpret_cast<void*>(GetProcAddress(dns, "DnsServiceRegister")));
        m_deregister = reinterpret_cast<MdnsRegister>(
            reinterpret_cast<void*>(GetProcAddress(dns, "DnsServiceDeRegister")));
        g_mdnsFree = reinterpret_cast<MdnsFree>(
            reinterpret_cast<void*>(GetProcAddress(dns, "DnsServiceFreeInstance")));
        m_host = dnsHostName();
        if (m_construct == nullptr || m_register == nullptr || m_deregister == nullptr || g_mdnsFree.load() == nullptr) {
            m_problem = "this Windows cannot announce over mDNS, so the phone finds this computer only by the address "
                        "it saw before";
            log::warning(kLog, "{}", m_problem);
        }
    }

    ~WindowsAnnouncer() override { announce({}, 0); }

    std::string problem() override
    {
        const std::lock_guard lock(m_mutex);
        return m_problem;
    }

    void announce(const std::set<std::string>& names, std::uint16_t port) override
    {
        const std::lock_guard lock(m_mutex);
        for (auto it = m_registered.begin(); it != m_registered.end();) {
            if (names.contains(it->first) && it->second->port == port) {
                ++it;
                continue;
            }
            if (m_deregister != nullptr) {
                static_cast<void>(m_deregister(&it->second->request, nullptr));
            }
            m_retired.push_back(std::move(it->second));
            it = m_registered.erase(it);
        }
        if (m_construct == nullptr || m_register == nullptr || port == 0) {
            return;
        }
        const std::string address = lanAddress();
        in_addr ip{};
        const bool haveIp = !address.empty() && inet_pton(AF_INET, address.c_str(), &ip) == 1;
        for (const std::string& name : names) {
            if (m_registered.contains(name)) {
                continue;
            }
            auto entry = std::make_unique<Entry>();
            entry->service = widened(std::format("{}.{}.local", name, kMdnsService));
            entry->ip = ip.S_un.S_addr;
            entry->port = port;
            entry->instance = m_construct(entry->service.c_str(), m_host.c_str(), haveIp ? &entry->ip : nullptr,
                                          nullptr, port, 0, 0, 0, nullptr, nullptr);
            if (entry->instance == nullptr) {
                continue;
            }
            entry->request = MdnsRequest{.version = kMdnsRequestVersion,
                                         .interfaceIndex = 0,
                                         .instance = entry->instance,
                                         .completed = &mdnsCompleted,
                                         .context = nullptr,
                                         .credentials = nullptr,
                                         .unicastEnabled = FALSE};
            if (const DWORD status = m_register(&entry->request, nullptr); status != kMdnsPending) {
                log::warning(kLog, "the companion could not be announced over mDNS (status {})", status);
                if (m_problem.empty()) {
                    m_problem = std::format("this computer's name was refused by the mDNS service (status {}), so "
                                            "the phone finds it only by the address it saw before",
                                            status);
                }
                m_retired.push_back(std::move(entry));
                continue;
            }
            log::info(kLog, "announcing {} over mDNS on port {}", name, port);
            m_registered.emplace(name, std::move(entry));
        }
    }

private:
    struct Entry {
        std::wstring service;
        DWORD ip = 0;
        std::uint16_t port = 0;
        MdnsInstance* instance = nullptr;
        MdnsRequest request{};
    };

    std::mutex m_mutex;
    MdnsConstruct m_construct = nullptr;
    MdnsRegister m_register = nullptr;
    MdnsRegister m_deregister = nullptr;
    std::wstring m_host;
    std::string m_problem;
    std::map<std::string, std::unique_ptr<Entry>> m_registered;
    std::vector<std::unique_ptr<Entry>> m_retired;
};

}

LanSocket::LanSocket(std::uintptr_t handle) noexcept
    : m_handle(handle)
{
    const BOOL noDelay = TRUE;
    setsockopt(static_cast<SOCKET>(m_handle), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay),
               sizeof(noDelay));
}

LanSocket::~LanSocket()
{
    closesocket(static_cast<SOCKET>(m_handle));
}

void LanSocket::setTimeouts(std::chrono::milliseconds read, std::chrono::milliseconds write) noexcept
{
    const auto option = [this](int name, std::chrono::milliseconds timeout) {
        const auto value = static_cast<DWORD>(std::clamp<std::chrono::milliseconds::rep>(timeout.count(), 0, MAXDWORD));
        setsockopt(static_cast<SOCKET>(m_handle), SOL_SOCKET, name, reinterpret_cast<const char*>(&value),
                   sizeof(value));
    };
    option(SO_RCVTIMEO, read);
    option(SO_SNDTIMEO, write);
}

bool LanSocket::writeAll(std::span<const std::uint8_t> bytes) noexcept
{
    while (!bytes.empty()) {
        const int length = static_cast<int>(std::min<std::size_t>(bytes.size(), INT_MAX));
        const int sent = ::send(static_cast<SOCKET>(m_handle), reinterpret_cast<const char*>(bytes.data()), length, 0);
        if (sent <= 0) {
            return false;
        }
        bytes = bytes.subspan(static_cast<std::size_t>(sent));
    }
    return true;
}

std::size_t LanSocket::readSome(std::span<std::uint8_t> bytes) noexcept
{
    const int length = static_cast<int>(std::min<std::size_t>(bytes.size(), INT_MAX));
    const int received = ::recv(static_cast<SOCKET>(m_handle), reinterpret_cast<char*>(bytes.data()), length, 0);
    m_timedOut = received == SOCKET_ERROR && WSAGetLastError() == WSAETIMEDOUT;
    return received > 0 ? static_cast<std::size_t>(received) : 0;
}

bool LanSocket::readExact(std::span<std::uint8_t> bytes) noexcept
{
    while (!bytes.empty()) {
        const std::size_t received = readSome(bytes);
        if (received == 0) {
            return false;
        }
        bytes = bytes.subspan(received);
    }
    return true;
}

void LanSocket::interrupt() noexcept
{
    shutdown(static_cast<SOCKET>(m_handle), SD_BOTH);
}

void LanSocket::finish() noexcept
{
    shutdown(static_cast<SOCKET>(m_handle), SD_SEND);
    setTimeouts(kDrainTimeout, kDrainTimeout);
    std::array<std::uint8_t, 512> scratch{};
    while (readSome(scratch) > 0) {
    }
}

LanListenerResult openLanListener(std::uint16_t port, bool loopbackOnly, int backlog) noexcept
{
    if (!ensureWinsock()) {
        log::warning(kLog, "the companion cannot listen on the local network: Winsock did not start");
        return {};
    }
    const SOCKET listener =
        WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (listener == INVALID_SOCKET) {
        return {};
    }
    const BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(loopbackOnly ? INADDR_LOOPBACK : INADDR_ANY);
    address.sin_port = htons(port);
    bool bound = bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    if (!bound && port != 0) {
        address.sin_port = 0;
        bound = bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    }
    if (!bound || listen(listener, backlog) != 0) {
        log::warning(kLog, "the companion cannot listen on the local network (error {})", WSAGetLastError());
        closesocket(listener);
        return {};
    }
    int size = sizeof(address);
    getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size);
    return {.handle = static_cast<std::uintptr_t>(listener), .port = ntohs(address.sin_port)};
}

void closeLanListener(std::uintptr_t handle) noexcept
{
    if (handle != kInvalidLanSocket) {
        closesocket(static_cast<SOCKET>(handle));
    }
}

LanAcceptResult acceptLanClient(std::uintptr_t listener, bool closing) noexcept
{
    const SOCKET client = accept(static_cast<SOCKET>(listener), nullptr, nullptr);
    if (client == INVALID_SOCKET) {
        const int error = WSAGetLastError();
        const bool fatal = closing || error == WSAENOTSOCK || error == WSAEINVAL || error == WSAEINTR;
        return {.client = kInvalidLanSocket, .fatal = fatal};
    }
    return {.client = static_cast<std::uintptr_t>(client), .fatal = false};
}

std::uint32_t defaultRouteInterface() noexcept
{
    SOCKADDR_INET destination{};
    destination.si_family = AF_INET;
    destination.Ipv4.sin_addr.s_addr = htonl(0x08080808U);
    NET_IFINDEX index = 0;
    if (GetBestInterfaceEx(reinterpret_cast<SOCKADDR*>(&destination), &index) != NO_ERROR) {
        return 0;
    }
    return static_cast<std::uint32_t>(index);
}

std::unique_ptr<LanAnnouncer> makeLanAnnouncer()
{
    return std::make_unique<WindowsAnnouncer>();
}

}
