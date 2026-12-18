// Linux capture device classification helpers and device enumeration stub.
#include "gs/capture/CaptureDevices.h"

#include <cstdint>
#include <cwctype>
#include <format>

namespace gs::capture {

namespace {

constexpr std::uint32_t kFnvBasis = 2166136261U;
constexpr std::uint32_t kFnvPrime = 16777619U;

bool beginsWith(std::wstring_view text, std::wstring_view prefix) noexcept
{
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t index = 0; index < prefix.size(); ++index) {
        if (std::towlower(static_cast<wint_t>(text[index])) !=
            std::towlower(static_cast<wint_t>(prefix[index]))) {
            return false;
        }
    }
    return true;
}

}

CaptureBus captureBusOf(std::wstring_view instanceId) noexcept
{
    if (beginsWith(instanceId, L"USB\\")) {
        return CaptureBus::Usb;
    }
    if (beginsWith(instanceId, L"PCI\\") || beginsWith(instanceId, L"PCIE\\")) {
        return CaptureBus::Pci;
    }
    if (beginsWith(instanceId, L"SWD\\")) {
        return CaptureBus::Software;
    }
    if (beginsWith(instanceId, L"ROOT\\")) {
        return CaptureBus::Root;
    }
    return CaptureBus::Other;
}

bool hardwareCaptureDevice(std::wstring_view instanceId, bool virtualCamera) noexcept
{
    if (virtualCamera) {
        return false;
    }
    const CaptureBus bus = captureBusOf(instanceId);
    return bus == CaptureBus::Usb || bus == CaptureBus::Pci;
}

bool builtInCamera(const CaptureDeviceInfo& device) noexcept
{
    return device.panelLocated && !device.removable;
}

std::string shortHash(std::wstring_view text)
{
    std::uint32_t hash = kFnvBasis;
    for (const wchar_t character : text) {
        const auto lower = static_cast<std::uint32_t>(std::towlower(static_cast<wint_t>(character)));
        hash ^= lower & 0xFFU;
        hash *= kFnvPrime;
        hash ^= (lower >> 8U) & 0xFFU;
        hash *= kFnvPrime;
    }
    return std::format("{:08x}", hash);
}

CaptureDeviceList listCaptureDevices()
{
    return {};
}

struct DeviceWatcher::Impl {
};

DeviceWatcher::DeviceWatcher(Changed)
    : m_impl(std::make_unique<Impl>())
{
}

DeviceWatcher::~DeviceWatcher() = default;

bool DeviceWatcher::started() const noexcept
{
    return false;
}

}
