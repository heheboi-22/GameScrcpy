// Linux libusb-1.0 USB phone enumeration and AOA control transfer backend.

#include "gs/platform/Usb.h"

#include <libusb.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <string>

namespace gs::platform {

namespace {

bool equalsIgnoringCase(std::wstring_view a, std::wstring_view b) noexcept
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](wchar_t x, wchar_t y) {
               return std::towlower(static_cast<wint_t>(x)) == std::towlower(static_cast<wint_t>(y));
           });
}

bool startsWithIgnoringCase(std::wstring_view text, std::wstring_view prefix) noexcept
{
    return text.size() >= prefix.size() && equalsIgnoringCase(text.substr(0, prefix.size()), prefix);
}

std::optional<std::uint16_t> hexAfter(std::wstring_view text, std::wstring_view key)
{
    for (std::size_t at = 0; at + key.size() + 4 <= text.size(); ++at) {
        if (!equalsIgnoringCase(text.substr(at, key.size()), key)) {
            continue;
        }
        std::uint16_t value = 0;
        for (const wchar_t digit : text.substr(at + key.size(), 4)) {
            if (!std::iswxdigit(static_cast<wint_t>(digit))) {
                return std::nullopt;
            }
            const auto lower = static_cast<wchar_t>(std::towlower(static_cast<wint_t>(digit)));
            value = static_cast<std::uint16_t>(value * 16 + (lower <= L'9' ? lower - L'0' : lower - L'a' + 10));
        }
        return value;
    }
    return std::nullopt;
}

UsbFailure mapLibusbError(int err) noexcept
{
    switch (err) {
    case LIBUSB_SUCCESS: return UsbFailure::None;
    case LIBUSB_ERROR_NO_DEVICE: return UsbFailure::Gone;
    case LIBUSB_ERROR_NOT_FOUND: return UsbFailure::NotFound;
    case LIBUSB_ERROR_BUSY: return UsbFailure::Busy;
    case LIBUSB_ERROR_ACCESS: return UsbFailure::Refused;
    default: return UsbFailure::NoDriver;
    }
}

}

std::optional<UsbInstance> usbInstanceOf(std::wstring_view instanceId)
{
    if (!startsWithIgnoringCase(instanceId, L"USB\\")) {
        return std::nullopt;
    }
    const std::size_t slash = instanceId.find(L'\\', 4);
    if (slash == std::wstring_view::npos) {
        return std::nullopt;
    }
    const std::wstring_view hardware = instanceId.substr(4, slash - 4);
    const std::wstring_view rest = instanceId.substr(slash + 1);
    const std::optional<std::uint16_t> vendor = hexAfter(hardware, L"VID_");
    const std::optional<std::uint16_t> product = hexAfter(hardware, L"PID_");
    if (!vendor || !product) {
        return std::nullopt;
    }
    UsbInstance instance{.vendorId = *vendor, .productId = *product};
    for (std::size_t at = 0; at + 4 <= hardware.size(); ++at) {
        if (equalsIgnoringCase(hardware.substr(at, 4), L"&MI_")) {
            instance.interfaceOf = true;
        }
    }
    const bool generated = rest.find(L'&') != std::wstring_view::npos;
    const bool readable = std::ranges::all_of(rest, [](wchar_t c) { return c > 0x20 && c < 0x7F; });
    if (!rest.empty() && readable) {
        std::string& target = generated ? instance.portPath : instance.serial;
        target.reserve(rest.size());
        for (const wchar_t c : rest) {
            target.push_back(static_cast<char>(c));
        }
    }
    return instance;
}

bool mayBeUsbPhone(const UsbFunctions& functions, bool accessory) noexcept
{
    return functions.adb || functions.mtp || accessory;
}

bool mayBeUsbPhoneCandidate(const UsbFunctions& functions) noexcept
{
    return !mayBeUsbPhone(functions, false) && functions.vendor && functions.winUsb;
}

std::optional<std::vector<std::uint8_t>> usbPortChainOf(std::wstring_view locationPath)
{
    std::vector<std::uint8_t> chain;
    std::wstring_view rest = locationPath;
    while (!rest.empty()) {
        const std::size_t at = rest.rfind(L"#USB(");
        if (at == std::wstring_view::npos) {
            break;
        }
        const std::wstring_view tail = rest.substr(at + 5);
        const std::size_t close = tail.find(L')');
        if (close == std::wstring_view::npos || close == 0) {
            return std::nullopt;
        }
        unsigned number = 0;
        for (const wchar_t digit : tail.substr(0, close)) {
            if (digit < L'0' || digit > L'9') {
                return std::nullopt;
            }
            number = number * 10 + static_cast<unsigned>(digit - L'0');
            if (number > 0xFF) {
                return std::nullopt;
            }
        }
        if (number == 0) {
            return std::nullopt;
        }
        chain.insert(chain.begin(), static_cast<std::uint8_t>(number));
        rest = rest.substr(0, at);
    }
    if (chain.empty()) {
        return std::nullopt;
    }
    return chain;
}

std::string usbLibraryVersion()
{
    const auto* v = ::libusb_get_version();
    if (!v)
        return "unknown";
    return std::to_string(v->major) + "." + std::to_string(v->minor) + "." + std::to_string(v->micro);
}

std::vector<UsbPhone> listUsbPhones()
{
    std::vector<UsbPhone> out;
    libusb_context* ctx = nullptr;
    if (::libusb_init(&ctx) != 0)
        return out;

    libusb_device** list = nullptr;
    const ssize_t count = ::libusb_get_device_list(ctx, &list);
    for (ssize_t i = 0; i < count; ++i) {
        libusb_device_descriptor desc{};
        if (::libusb_get_device_descriptor(list[i], &desc) != 0)
            continue;
        if (desc.bDeviceClass == LIBUSB_CLASS_HUB)
            continue;

        UsbPhone phone{};
        phone.vendorId = desc.idVendor;
        phone.productId = desc.idProduct;
        phone.driver = UsbDriver::Ready;

        std::uint8_t ports[8]{};
        const int nPorts = ::libusb_get_port_numbers(list[i], ports, sizeof(ports));
        if (nPorts > 0)
            phone.portNumbers.assign(ports, ports + nPorts);

        libusb_device_handle* handle = nullptr;
        if (::libusb_open(list[i], &handle) == 0) {
            unsigned char buf[256]{};
            if (desc.iSerialNumber != 0
                && ::libusb_get_string_descriptor_ascii(handle, desc.iSerialNumber, buf, sizeof(buf) - 1) > 0) {
                phone.serial = reinterpret_cast<const char*>(buf);
            }
            if (desc.iProduct != 0
                && ::libusb_get_string_descriptor_ascii(handle, desc.iProduct, buf, sizeof(buf) - 1) > 0) {
                phone.name = reinterpret_cast<const char*>(buf);
            }
            ::libusb_close(handle);
        }
        if (!phone.serial.empty())
            out.push_back(std::move(phone));
    }

    if (list)
        ::libusb_free_device_list(list, 1);
    ::libusb_exit(ctx);
    return out;
}

struct UsbDevice::Impl {
    libusb_context* ctx = nullptr;
    libusb_device_handle* handle = nullptr;
    std::size_t maxPacket = 64;
    UsbFailure lastFailure = UsbFailure::None;

    ~Impl()
    {
        if (handle)
            ::libusb_close(handle);
        if (ctx)
            ::libusb_exit(ctx);
    }
};

UsbDevice::UsbDevice(std::unique_ptr<Impl> impl)
    : m_impl(std::move(impl))
{
}

UsbDevice::~UsbDevice() = default;

std::unique_ptr<UsbDevice> UsbDevice::open(const UsbPhone& phone, UsbFailure& failure)
{
    failure = UsbFailure::NotFound;
    auto impl = std::make_unique<Impl>();
    if (::libusb_init(&impl->ctx) != 0) {
        failure = UsbFailure::NoDriver;
        return nullptr;
    }

    libusb_device** list = nullptr;
    const ssize_t count = ::libusb_get_device_list(impl->ctx, &list);
    for (ssize_t i = 0; i < count; ++i) {
        libusb_device_descriptor desc{};
        if (::libusb_get_device_descriptor(list[i], &desc) != 0)
            continue;
        if (desc.idVendor != phone.vendorId || desc.idProduct != phone.productId)
            continue;
        libusb_device_handle* handle = nullptr;
        const int rc = ::libusb_open(list[i], &handle);
        if (rc != 0) {
            failure = mapLibusbError(rc);
            continue;
        }
        impl->handle = handle;
        impl->maxPacket = desc.bMaxPacketSize0 ? desc.bMaxPacketSize0 : 64;
        failure = UsbFailure::None;
        break;
    }
    if (list)
        ::libusb_free_device_list(list, 1);
    if (!impl->handle)
        return nullptr;
    return std::unique_ptr<UsbDevice>(new UsbDevice(std::move(impl)));
}

bool UsbDevice::controlOut(std::uint8_t request, std::uint16_t value, std::uint16_t index,
                           std::span<const std::uint8_t> data)
{
    if (!m_impl || !m_impl->handle)
        return false;
    const int rc = ::libusb_control_transfer(
        m_impl->handle,
        static_cast<std::uint8_t>(static_cast<unsigned>(LIBUSB_ENDPOINT_OUT) | static_cast<unsigned>(LIBUSB_REQUEST_TYPE_VENDOR) | static_cast<unsigned>(LIBUSB_RECIPIENT_DEVICE)),
        request, value, index,
        const_cast<unsigned char*>(data.data()), static_cast<std::uint16_t>(data.size()), 1000);
    if (rc < 0) {
        m_impl->lastFailure = mapLibusbError(rc);
        return false;
    }
    m_impl->lastFailure = UsbFailure::None;
    return true;
}

std::optional<std::vector<std::uint8_t>> UsbDevice::controlIn(std::uint8_t request, std::uint16_t value,
                                                              std::uint16_t index, std::size_t length)
{
    if (!m_impl || !m_impl->handle)
        return std::nullopt;
    std::vector<std::uint8_t> buf(length);
    const int rc = ::libusb_control_transfer(
        m_impl->handle,
        static_cast<std::uint8_t>(static_cast<unsigned>(LIBUSB_ENDPOINT_IN) | static_cast<unsigned>(LIBUSB_REQUEST_TYPE_VENDOR) | static_cast<unsigned>(LIBUSB_RECIPIENT_DEVICE)),
        request, value, index,
        buf.data(), static_cast<std::uint16_t>(buf.size()), 1000);
    if (rc < 0) {
        m_impl->lastFailure = mapLibusbError(rc);
        return std::nullopt;
    }
    buf.resize(static_cast<std::size_t>(rc));
    m_impl->lastFailure = UsbFailure::None;
    return buf;
}

std::size_t UsbDevice::maxPacketSize() const noexcept
{
    return m_impl ? m_impl->maxPacket : 0;
}

UsbFailure UsbDevice::failure() const noexcept
{
    return m_impl ? m_impl->lastFailure : UsbFailure::NotFound;
}

struct UsbWatcher::Impl {
    Changed changed;
};

UsbWatcher::UsbWatcher(Changed changed)
    : m_impl(std::make_unique<Impl>(Impl{std::move(changed)}))
{
}

UsbWatcher::~UsbWatcher() = default;

bool UsbWatcher::started() const noexcept
{
    return m_impl != nullptr;
}

}
