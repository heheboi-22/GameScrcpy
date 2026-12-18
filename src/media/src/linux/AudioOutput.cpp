#include "../AudioOutput.h"

#include "gs/base/Log.h"
#include "gs/platform/Thread.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_init.h>

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <format>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gs::media {

namespace {

constexpr std::string_view kLog = "audio";
constexpr std::uint32_t kDefaultPeriodFrames = 480;

std::mutex& sdlAudioMutex()
{
    static std::mutex mutex;
    return mutex;
}

bool ensureSdlAudio()
{
    const std::scoped_lock lock(sdlAudioMutex());
    if ((SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO) != 0U) {
        return true;
    }
    return SDL_InitSubSystem(SDL_INIT_AUDIO);
}

void applyGain(std::span<float> samples, int channels, float& current, float target)
{
    if (current == target) {
        if (target != 1.0f) {
            for (float& sample : samples) {
                sample *= target;
            }
        }
        return;
    }
    const std::size_t frames = samples.size() / static_cast<std::size_t>(channels);
    if (frames == 0) {
        return;
    }
    for (std::size_t frame = 0; frame < frames; ++frame) {
        const float gain =
            current + (target - current) * static_cast<float>(frame + 1) / static_cast<float>(frames);
        for (int channel = 0; channel < channels; ++channel) {
            samples[frame * static_cast<std::size_t>(channels) + static_cast<std::size_t>(channel)] *= gain;
        }
    }
    current = target;
}

}

std::chrono::milliseconds audioRetryDelay(int failedTries) noexcept
{
    std::chrono::milliseconds delay = kFirstRetry;
    for (int tryIndex = 0; tryIndex < failedTries && delay < kMostRetry; ++tryIndex) {
        delay *= 2;
    }
    return std::min(delay, kMostRetry);
}

std::string audioProblemText(unsigned code)
{
    return std::format("the default output device cannot be opened ({:#010x})", code);
}

struct AudioOutput::Wake {
    std::mutex mutex;
    std::condition_variable_any cv;
    AudioRegulator* source = nullptr;
    const std::atomic<float>* gainTarget = nullptr;
    int channels = 2;
    float currentGain = 1.0f;
    std::vector<float> scratch;

    static void SDLCALL feedCallback(void* userdata, SDL_AudioStream* stream, int additionalAmount, int)
    {
        if (userdata == nullptr || stream == nullptr || additionalAmount <= 0) {
            return;
        }
        auto& wake = *static_cast<Wake*>(userdata);
        const std::size_t sampleBytes = sizeof(float);
        const std::size_t frameBytes = sampleBytes * static_cast<std::size_t>(wake.channels);
        const std::size_t frames = (static_cast<std::size_t>(additionalAmount) + frameBytes - 1) / frameBytes;
        const std::size_t sampleCount = frames * static_cast<std::size_t>(wake.channels);
        if (wake.scratch.size() < sampleCount) {
            wake.scratch.resize(sampleCount);
        }
        const std::span<float> buffer(wake.scratch.data(), sampleCount);
        wake.source->pull(buffer);
        applyGain(buffer, wake.channels, wake.currentGain, wake.gainTarget->load(std::memory_order_relaxed));
        SDL_PutAudioStreamData(stream, buffer.data(), static_cast<int>(sampleCount * sampleBytes));
    }
};

AudioOutput::AudioOutput(AudioRegulator& source, int channels, int sampleRate, const std::atomic<float>& gain)
    : m_source(source),
      m_channels(channels),
      m_sampleRate(sampleRate),
      m_gain(gain),
      m_wake(std::make_unique<Wake>()),
      m_thread([this](const std::stop_token& stop) { run(stop); })
{
}

AudioOutput::~AudioOutput() = default;

std::string AudioOutput::problem() const
{
    const std::scoped_lock lock(m_problemMutex);
    return m_problem;
}

void AudioOutput::setProblem(std::string problem)
{
    const std::scoped_lock lock(m_problemMutex);
    m_problem = std::move(problem);
}

void AudioOutput::run(const std::stop_token& stop)
{
    platform::setCurrentThreadName("gs-audio-out");
    m_wake->source = &m_source;
    m_wake->gainTarget = &m_gain;
    m_wake->channels = m_channels;
    m_wake->currentGain = m_gain.load(std::memory_order_relaxed);

    int failedTries = 0;
    std::string lastError;
    while (!stop.stop_requested()) {
        if (!ensureSdlAudio()) {
            const std::string detail = SDL_GetError();
            if (detail != lastError) {
                log::warning(kLog, "no sound: SDL audio unavailable ({})", detail);
                lastError = detail;
            }
            setProblem(std::format("the audio system is unavailable ({})", detail));
            m_period.store(0, std::memory_order_relaxed);
            const auto delay = audioRetryDelay(failedTries++);
            std::unique_lock lock(m_wake->mutex);
            m_wake->cv.wait_for(lock, stop, delay, [&stop] { return stop.stop_requested(); });
            continue;
        }

        SDL_AudioSpec spec{};
        spec.format = SDL_AUDIO_F32;
        spec.channels = m_channels;
        spec.freq = m_sampleRate;

        SDL_AudioStream* stream =
            SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &Wake::feedCallback, m_wake.get());
        if (stream == nullptr) {
            const std::string detail = SDL_GetError();
            if (detail != lastError) {
                log::warning(kLog, "no sound: {}", detail);
                lastError = detail;
            }
            setProblem(std::format("the default output device cannot be opened ({})", detail));
            m_period.store(0, std::memory_order_relaxed);
            const auto delay = audioRetryDelay(failedTries++);
            std::unique_lock lock(m_wake->mutex);
            m_wake->cv.wait_for(lock, stop, delay, [&stop] { return stop.stop_requested(); });
            continue;
        }

        failedTries = 0;
        lastError.clear();
        setProblem({});

        const SDL_AudioDeviceID deviceId = SDL_GetAudioStreamDevice(stream);
        int sampleFrames = 0;
        SDL_AudioSpec deviceSpec{};
        if (deviceId != 0 && SDL_GetAudioDeviceFormat(deviceId, &deviceSpec, &sampleFrames) && sampleFrames > 0) {
            m_period.store(static_cast<std::uint32_t>(sampleFrames), std::memory_order_relaxed);
        } else {
            m_period.store(kDefaultPeriodFrames, std::memory_order_relaxed);
        }
        m_lowLatency.store(true, std::memory_order_relaxed);
        log::info(kLog, "playing on the default SDL3 audio device: period {} frames ({:.1f} ms)",
                  m_period.load(std::memory_order_relaxed),
                  static_cast<double>(m_period.load(std::memory_order_relaxed)) * 1000.0 / m_sampleRate);

        SDL_ResumeAudioStreamDevice(stream);
        {
            std::unique_lock lock(m_wake->mutex);
            m_wake->cv.wait(lock, stop, [&stop] { return stop.stop_requested(); });
        }
        SDL_DestroyAudioStream(stream);
    }
}

}
