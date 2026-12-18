// Linux capture audio pairing helpers and endpoint enumeration stub.
#include "gs/capture/AudioPairing.h"

#include <algorithm>
#include <array>
#include <cwctype>

namespace gs::capture {

namespace {

std::wstring_view bare(std::wstring_view text) noexcept
{
    if (text.size() >= 2 && text.front() == L'{' && text.back() == L'}') {
        text.remove_prefix(1);
        text.remove_suffix(1);
    }
    return text;
}

bool shared(std::wstring_view container) noexcept
{
    constexpr std::array<std::wstring_view, 2> kShared{L"00000000-0000-0000-0000-000000000000",
                                                       L"00000000-0000-0000-ffff-ffffffffffff"};
    return std::ranges::any_of(kShared, [container](std::wstring_view known) { return sameContainer(known, container); });
}

}

bool sameContainer(std::wstring_view a, std::wstring_view b) noexcept
{
    const std::wstring_view left = bare(a);
    const std::wstring_view right = bare(b);
    return !left.empty() && left.size() == right.size() &&
           std::equal(left.begin(), left.end(), right.begin(), [](wchar_t x, wchar_t y) {
               return std::towlower(static_cast<wint_t>(x)) == std::towlower(static_cast<wint_t>(y));
           });
}

std::optional<std::size_t> pairedEndpoint(std::wstring_view videoContainer,
                                          std::span<const AudioEndpoint> endpoints) noexcept
{
    if (bare(videoContainer).empty() || shared(videoContainer)) {
        return std::nullopt;
    }
    for (std::size_t index = 0; index < endpoints.size(); ++index) {
        if (sameContainer(endpoints[index].container, videoContainer)) {
            return index;
        }
    }
    return std::nullopt;
}

AudioEndpointList listCaptureEndpoints()
{
    return {};
}

}
