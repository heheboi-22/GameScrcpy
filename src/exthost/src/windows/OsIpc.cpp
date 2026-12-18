#include "OsIpc.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <utility>

namespace gs::exthost::detail {

namespace {

HANDLE toWinHandle(IpcHandle handle) noexcept
{
    return validHandle(handle) ? reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(handle)) : nullptr;
}

IpcHandle fromWinHandle(HANDLE handle) noexcept
{
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE) {
        return kInvalidHandle;
    }
    return static_cast<IpcHandle>(reinterpret_cast<std::uintptr_t>(handle));
}

}

DynamicLibrary::~DynamicLibrary()
{
    close();
}

DynamicLibrary::DynamicLibrary(DynamicLibrary&& other) noexcept
    : m_handle(std::exchange(other.m_handle, nullptr))
{
}

DynamicLibrary& DynamicLibrary::operator=(DynamicLibrary&& other) noexcept
{
    if (this != &other) {
        close();
        m_handle = std::exchange(other.m_handle, nullptr);
    }
    return *this;
}

std::optional<DynamicLibrary> DynamicLibrary::open(const std::filesystem::path& path, std::string& problem)
{
    const HMODULE mod =
        LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (mod == nullptr) {
        problem = "Windows could not load the DLL (error " + std::to_string(GetLastError()) + ")";
        return std::nullopt;
    }
    return DynamicLibrary(static_cast<void*>(mod));
}

bool DynamicLibrary::isLoaded(const std::filesystem::path& path)
{
    std::error_code error;
    const std::filesystem::path full = std::filesystem::absolute(path, error);
    if (error) {
        return false;
    }
    HMODULE loaded = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, full.c_str(), &loaded) != 0;
}

void* DynamicLibrary::symbol(const char* name) const noexcept
{
    if (m_handle == nullptr || name == nullptr) {
        return nullptr;
    }
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(m_handle), name));
}

void DynamicLibrary::close() noexcept
{
    if (m_handle != nullptr) {
        FreeLibrary(static_cast<HMODULE>(m_handle));
        m_handle = nullptr;
    }
}

bool createSharedMemory(std::size_t bytes, IpcHandle& outHandle, void*& outView) noexcept
{
    outHandle = kInvalidHandle;
    outView = nullptr;
    if (bytes == 0) {
        return false;
    }
    const auto total = static_cast<std::uint64_t>(bytes);
    const HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                              static_cast<DWORD>(total >> 32),
                                              static_cast<DWORD>(total & 0xFFFFFFFFu), nullptr);
    if (mapping == nullptr) {
        return false;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, bytes);
    if (view == nullptr) {
        CloseHandle(mapping);
        return false;
    }
    outHandle = fromWinHandle(mapping);
    outView = view;
    return true;
}

bool openSharedMemory(IpcHandle handle, std::size_t bytes, bool readOnly, void*& outView) noexcept
{
    outView = nullptr;
    const HANDLE mapping = toWinHandle(handle);
    if (mapping == nullptr || bytes == 0) {
        return false;
    }
    outView = MapViewOfFile(mapping, readOnly ? FILE_MAP_READ : FILE_MAP_ALL_ACCESS, 0, 0, bytes);
    return outView != nullptr;
}

void closeSharedMemory(IpcHandle& handle, void*& view, std::size_t) noexcept
{
    if (view != nullptr) {
        UnmapViewOfFile(view);
        view = nullptr;
    }
    closeHandle(handle);
}

void closeHandle(IpcHandle& handle) noexcept
{
    if (validHandle(handle)) {
        CloseHandle(toWinHandle(handle));
        handle = kInvalidHandle;
    }
}

IpcHandle createWakeEvent() noexcept
{
    return fromWinHandle(CreateEventW(nullptr, FALSE, FALSE, nullptr));
}

void signalWakeEvent(IpcHandle handle) noexcept
{
    if (const HANDLE h = toWinHandle(handle); h != nullptr) {
        SetEvent(h);
    }
}

void closeWakeEvent(IpcHandle& handle) noexcept
{
    closeHandle(handle);
}

bool waitWakeEvent(IpcHandle handle, std::chrono::milliseconds timeout) noexcept
{
    const HANDLE h = toWinHandle(handle);
    if (h == nullptr) {
        return false;
    }
    const DWORD ms = timeout.count() < 0 ? 0 : static_cast<DWORD>(timeout.count());
    return WaitForSingleObject(h, ms) == WAIT_OBJECT_0;
}

bool waitWakeEventOrStop(IpcHandle handle, const std::stop_token& stop) noexcept
{
    const HANDLE h = toWinHandle(handle);
    if (h == nullptr) {
        return false;
    }
    if (stop.stop_requested()) {
        return false;
    }
    const std::stop_callback onStop(stop, [h] { SetEvent(h); });
    const DWORD waited = WaitForSingleObject(h, INFINITE);
    return waited == WAIT_OBJECT_0 && !stop.stop_requested();
}

WaitOutcome waitAny(std::span<const WaitTarget> targets, std::optional<std::chrono::milliseconds> timeout) noexcept
{
    std::array<HANDLE, 3> handles{};
    DWORD count = 0;
    for (const WaitTarget& target : targets) {
        if (count >= handles.size()) {
            break;
        }
        if (const HANDLE h = toWinHandle(target.handle); h != nullptr) {
            handles[count++] = h;
        }
    }
    if (count == 0) {
        return WaitOutcome::Error;
    }
    const DWORD ms = timeout ? static_cast<DWORD>(std::max<std::int64_t>(timeout->count(), 0)) : INFINITE;
    const DWORD waited = WaitForMultipleObjects(count, handles.data(), FALSE, ms);
    if (waited == WAIT_TIMEOUT) {
        return WaitOutcome::Timeout;
    }
    if (waited == WAIT_OBJECT_0) {
        return WaitOutcome::First;
    }
    if (waited == WAIT_OBJECT_0 + 1) {
        return WaitOutcome::Second;
    }
    if (waited == WAIT_OBJECT_0 + 2) {
        return WaitOutcome::Third;
    }
    return WaitOutcome::Error;
}

bool HandleBridge::createPair(HandleBridge& out) noexcept
{
    out = HandleBridge{};
    out.isParent = true;
    return true;
}

HandleBridge HandleBridge::adoptChild(IpcHandle) noexcept
{
    HandleBridge bridge{};
    bridge.isParent = false;
    return bridge;
}

void HandleBridge::closeChildEndpoint() noexcept
{
}

void HandleBridge::close() noexcept
{
    localSocket = kInvalidHandle;
    childSocket = kInvalidHandle;
}

bool HandleBridge::sendHandle(IpcHandle peerProcess, IpcHandle localHandle, bool readOnly,
                              std::uint64_t& outToken) noexcept
{
    outToken = 0;
    if (!validHandle(localHandle)) {
        return true;
    }
    if (!isParent) {
        outToken = static_cast<std::uint64_t>(static_cast<std::uintptr_t>(localHandle));
        return true;
    }
    const HANDLE peer = toWinHandle(peerProcess);
    if (peer == nullptr) {
        return false;
    }
    HANDLE copy = nullptr;
    const BOOL ok = readOnly ? DuplicateHandle(GetCurrentProcess(), toWinHandle(localHandle), peer, &copy,
                                               FILE_MAP_READ, FALSE, 0)
                             : DuplicateHandle(GetCurrentProcess(), toWinHandle(localHandle), peer, &copy, 0, FALSE,
                                               DUPLICATE_SAME_ACCESS);
    if (ok == FALSE) {
        return false;
    }
    outToken = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(copy));
    return true;
}

IpcHandle HandleBridge::receiveHandle(IpcHandle peerProcess, std::uint64_t token) noexcept
{
    if (token == 0) {
        return kInvalidHandle;
    }
    if (!isParent) {
        return fromWinHandle(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(token)));
    }
    const HANDLE peer = toWinHandle(peerProcess);
    if (peer == nullptr) {
        return kInvalidHandle;
    }
    HANDLE local = nullptr;
    if (DuplicateHandle(peer, reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(token)), GetCurrentProcess(), &local,
                        0, FALSE, DUPLICATE_SAME_ACCESS) == FALSE) {
        return kInvalidHandle;
    }
    return fromWinHandle(local);
}

void HandleBridge::discardSentHandle(IpcHandle peerProcess, std::uint64_t token) noexcept
{
    if (!isParent || token == 0) {
        return;
    }
    if (const HANDLE peer = toWinHandle(peerProcess); peer != nullptr) {
        DuplicateHandle(peer, reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(token)), nullptr, nullptr, 0,
                        FALSE, DUPLICATE_CLOSE_SOURCE);
    }
}

}
