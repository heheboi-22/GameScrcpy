// Linux capture demo source stub behind CaptureDemoSource.
#include "CaptureDemo.h"

#include <utility>

namespace gs::app {

CaptureDemoSource::CaptureDemoSource(media::NativeGpuDevice device, std::filesystem::path recording)
    : m_device(device)
    , m_recording(std::move(recording))
    , m_problem("Capture demo playback is not available on Linux yet")
{
}

CaptureDemoSource::~CaptureDemoSource()
{
    stop();
}

bool CaptureDemoSource::start(capture::SampleSink&, const std::string&)
{
    return false;
}

void CaptureDemoSource::stop()
{
    if (m_player.joinable()) {
        m_player.request_stop();
        m_player.join();
    }
}

std::string CaptureDemoSource::problem() const
{
    const std::lock_guard lock(m_mutex);
    return m_problem;
}

std::string CaptureDemoSource::load()
{
    return m_problem;
}

void CaptureDemoSource::run(const std::stop_token&, capture::SampleSink&) {}

void CaptureDemoSource::fail(std::string reason)
{
    const std::lock_guard lock(m_mutex);
    m_problem = std::move(reason);
}

}
