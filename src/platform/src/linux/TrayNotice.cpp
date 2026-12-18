// Linux system tray notice backend stub (StatusNotifierItem hook point).

#include "gs/platform/TrayNotice.h"

namespace gs::platform {

struct TrayNotice::Impl {
    std::function<void()> clicked;
    std::function<void()> activated;
    std::function<void(TrayMenuAnchor)> menuRequested;
    std::wstring tooltip;
};

TrayNotice::TrayNotice(std::function<void()> clicked)
    : m_impl(std::make_unique<Impl>(Impl{std::move(clicked), {}, {}, {}}))
{
}

TrayNotice::~TrayNotice() = default;

bool TrayNotice::show(const std::wstring& /*title*/, const std::wstring& /*text*/)
{
    return false;
}

bool TrayNotice::showIcon()
{
    return false;
}

void TrayNotice::setActivated(std::function<void()> activated)
{
    if (m_impl)
        m_impl->activated = std::move(activated);
}

void TrayNotice::setToolTip(std::wstring text)
{
    if (m_impl)
        m_impl->tooltip = std::move(text);
}

void TrayNotice::setMenuRequested(std::function<void(TrayMenuAnchor)> requested)
{
    if (m_impl)
        m_impl->menuRequested = std::move(requested);
}

bool TrayNotice::bringForward(std::uintptr_t /*window*/)
{
    return false;
}

}
