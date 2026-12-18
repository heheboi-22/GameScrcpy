// Linux capture source stub behind MediaFoundationSource.
#include "gs/capture/MediaFoundationSource.h"

#include <utility>

namespace gs::capture {

struct MediaFoundationSource::Shared {
};

MediaFoundationSource::MediaFoundationSource(std::wstring link, std::wstring container, media::NativeGpuDevice device)
    : m_link(std::move(link))
    , m_container(std::move(container))
    , m_device(device)
    , m_shared(std::make_shared<Shared>())
{
}

MediaFoundationSource::~MediaFoundationSource() = default;

bool MediaFoundationSource::start(SampleSink&, const std::string&)
{
    return false;
}

void MediaFoundationSource::stop() {}

std::string MediaFoundationSource::problem() const
{
    return "Video capture cards are not supported on Linux yet";
}

CaptureProblem MediaFoundationSource::problemCode() const
{
    return CaptureProblem::MediaFoundation;
}

void MediaFoundationSource::run(const std::stop_token&, std::string) {}

}
