// Linux desktop notification backend stub (D-Bus freedesktop.Notifications hook point).

#include "gs/platform/Toast.h"

namespace gs::platform {

struct Toast::Impl {
    std::wstring appId;
};

std::string_view toastAvailabilityName(ToastAvailability availability) noexcept
{
    switch (availability) {
    case ToastAvailability::Ready: return "ready";
    case ToastAvailability::NoIdentity: return "no_identity";
    case ToastAvailability::OffForApp: return "off_for_app";
    case ToastAvailability::OffForUser: return "off_for_user";
    case ToastAvailability::OffByPolicy: return "off_by_policy";
    case ToastAvailability::Unsupported: return "unsupported";
    }
    return "unsupported";
}

bool prepareApplicationIdentity(std::wstring_view /*applicationId*/)
{
    return true;
}

Toast::Toast(std::wstring applicationId)
    : m_impl(std::make_unique<Impl>(Impl{std::move(applicationId)}))
{
}

Toast::~Toast() = default;

ToastAvailability Toast::availability() const
{
    return ToastAvailability::Unsupported;
}

bool Toast::show(const ToastContent& /*content*/, std::function<void(std::wstring action)> /*chosen*/)
{
    return false;
}

}
