// Linux capture audio stub behind the shared AudioCapture interface.
#include "gs/capture/AudioCapture.h"

#include <utility>

namespace gs::capture {

struct AudioCapture::Wake {
};

AudioCapture::AudioCapture(std::wstring endpoint, Samples samples)
    : m_endpoint(std::move(endpoint))
    , m_samples(std::move(samples))
    , m_wake(std::make_unique<Wake>())
    , m_problem("Capture audio input is not available on Linux yet")
{
}

AudioCapture::~AudioCapture() = default;

std::string AudioCapture::problem() const
{
    const std::lock_guard lock(m_mutex);
    return m_problem;
}

void AudioCapture::run(const std::stop_token&) {}

void AudioCapture::fail(std::string reason)
{
    const std::lock_guard lock(m_mutex);
    m_problem = std::move(reason);
}

}
