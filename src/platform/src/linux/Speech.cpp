// Linux speech synthesis/recognition stub backend.

#include "gs/platform/Speech.h"

#include <atomic>

namespace gs::platform {

struct SystemSpeech::Impl {
    std::atomic<std::uint64_t> nextId{1};
};

SystemSpeech::SystemSpeech(SpeechOutput /*output*/)
    : m_impl(std::make_unique<Impl>())
{
}

SystemSpeech::~SystemSpeech() = default;

std::vector<SpeechVoice> SystemSpeech::voices() const
{
    return {};
}

std::vector<std::string> SystemSpeech::languages() const
{
    return {};
}

std::uint64_t SystemSpeech::say(SpeechLine /*line*/, Spoken spoken)
{
    const auto id = m_impl ? m_impl->nextId.fetch_add(1, std::memory_order_relaxed) : 1;
    if (spoken)
        spoken(false, "Speech synthesis is not available on this Linux build");
    return id;
}

void SystemSpeech::stop(std::uint64_t /*id*/)
{
}

std::uint64_t SystemSpeech::listen(SpeechCommands /*commands*/, Heard /*heard*/, Stopped stopped)
{
    const auto id = m_impl ? m_impl->nextId.fetch_add(1, std::memory_order_relaxed) : 1;
    if (stopped)
        stopped("Speech recognition is not available on this Linux build");
    return id;
}

void SystemSpeech::unlisten(std::uint64_t /*id*/)
{
}

std::optional<std::vector<std::uint8_t>> SystemSpeech::record(const SpeechLine& /*line*/)
{
    return std::nullopt;
}

void SystemSpeech::hearFrom(std::vector<std::uint8_t> /*pcm*/)
{
}

}
