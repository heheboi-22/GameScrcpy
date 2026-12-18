#include "gs/exthost/Hosted.h"

#include "Channel.h"
#include "HostProcess.h"
#include "ImageSection.h"
#include "MediaRing.h"
#include "OsIpc.h"
#include "StepWatch.h"
#include "Store.h"
#include "TapSection.h"
#include "Wire.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <utility>

namespace gs::exthost {

namespace {

using Steady = std::chrono::steady_clock;

constexpr std::chrono::milliseconds kPollMs{250};
constexpr std::chrono::milliseconds kStopWaitMs{2'000};
constexpr std::chrono::milliseconds kClaimWantedWait{1'000};
constexpr std::size_t kStreamWindow = 128 * 1024;
constexpr int kWarning = 1;
constexpr std::size_t kMostContainedLines = 200;
constexpr std::size_t kMostContainedNotices = 3;
constexpr std::size_t kMostContainedDeviceChanges = 4;
constexpr std::size_t kMostContainedTransportChanges = 4;
constexpr std::size_t kMostContainedSourceChanges = 4;
constexpr std::size_t kMostContainedInputs = 2 * kMostInputSources * kMostInputEventsPerSecond;
constexpr std::chrono::seconds kPaceWindow{1};
constexpr std::chrono::seconds kLateStepLogWindow{60};
constexpr std::chrono::seconds kNoticeWindow{10};

class Pace
{
public:
    enum class Verdict : std::uint8_t { Pass, FirstDropped, Dropped };

    Pace(std::chrono::milliseconds window, std::size_t most, std::string overflow)
        : m_window(window)
        , m_most(most)
        , m_overflow(std::move(overflow))
    {
    }

    [[nodiscard]] const std::string& overflow() const noexcept { return m_overflow; }

    [[nodiscard]] Verdict pass(Steady::time_point now) noexcept
    {
        if (now - m_start >= m_window) {
            m_start = now;
            m_count = 0;
        }
        if (m_count < m_most) {
            ++m_count;
            return Verdict::Pass;
        }
        if (m_count == m_most) {
            ++m_count;
            return Verdict::FirstDropped;
        }
        return Verdict::Dropped;
    }

private:
    std::chrono::milliseconds m_window;
    std::size_t m_most;
    std::string m_overflow;
    Steady::time_point m_start{};
    std::size_t m_count = 0;
};

std::string utf8(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

bool drawable(const Shape& shape)
{
    return std::isfinite(shape.x) && std::isfinite(shape.y) && std::isfinite(shape.x2) && std::isfinite(shape.y2) &&
           validUtf8(shape.text);
}

struct Instance {
    detail::Channel channel;
    detail::HostProcess process;
};

std::optional<Instance> launch(const HostedOptions& options, std::string& problem)
{
    std::optional<detail::Channel> channel = detail::Channel::create();
    if (!channel) {
        problem = "the channel to gs-exthost could not be made";
        return std::nullopt;
    }
    detail::WireWriter start;
    start.text(utf8(options.dll));
    start.text(options.container.empty() ? utf8(options.store) : std::string());
    start.u32(static_cast<std::uint32_t>(options.granted.size()));
    for (const std::string& permission : options.granted) {
        start.text(permission);
    }
    start.text(options.settings.size() <= kMostSettingsBytes ? std::string_view(options.settings) : std::string_view());
    start.inputs(options.inputs);
    if (!channel->toHost().write(detail::Kind::Start, 0, start.bytes())) {
        problem = "the start of gs-exthost could not be written";
        return std::nullopt;
    }
    std::optional<detail::HostProcess> started = detail::HostProcess::launch(options, *channel, problem);
    if (!started) {
        return std::nullopt;
    }
    return Instance{std::move(*channel), std::move(*started)};
}

}

struct HostedModule::Impl {
    enum class State : std::uint8_t { Starting, Ready, Restarting, Stopped };

    explicit Impl(HostedOptions given)
        : options(std::move(given))
        , wake(detail::createWakeEvent())
    {
        claimLink->impl = this;
        if (!options.container.empty()) {
            store.emplace(options.store);
        }
    }

    ~Impl()
    {
        {
            const std::scoped_lock lock(claimLink->mutex);
            claimLink->impl = nullptr;
        }
        {
            const std::scoped_lock lock(mutex);
            closing = true;
            if (channel && channel->toHost().write(detail::Kind::Stop, 0, {})) {
                detail::signalWakeEvent(channel->toHostEvent());
            }
        }
        reader.request_stop();
        detail::signalWakeEvent(wake);
        if (reader.joinable()) {
            reader.join();
        }
        failJobs("the extension stopped before the job ended");
        failStreams("the extension stopped");
        endStreams("the extension stopped");
        if (process.valid()) {
            if (!process.waitForExit(kStopWaitMs)) {
                stopReason = StopReason::Closing;
                process.terminate();
            }
            process.close();
        }
        detail::closeWakeEvent(wake);
    }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;

    struct Remote {
        InstanceKind kind = InstanceKind::Attachment;
        std::uint32_t index = 0;
        std::string params;
        std::uint64_t seed = 0;
        std::uint64_t generation = 0;
        bool opened = false;
        std::mutex stepMutex;
        std::uint64_t pending = 0;
        std::uint64_t pendingGeneration = 0;
        bool closing = false;
    };

    bool openRemote(std::uint64_t id, Remote& remote)
    {
        if (state != State::Ready || !channel) {
            return false;
        }
        detail::WireWriter payload;
        payload.u32(static_cast<std::uint32_t>(remote.kind));
        payload.u32(remote.index);
        payload.u64(remote.seed);
        payload.text(remote.params);
        if (!channel->toHost().write(detail::Kind::InstanceOpen, id, payload.bytes())) {
            return false;
        }
        remote.generation = generation;
        remote.opened = true;
        return true;
    }

    std::string noteLate(std::chrono::microseconds budget)
    {
        if (!steps.note(Steady::now(), kLateStepLogWindow)) {
            return {};
        }
        return std::format("a step did not answer within {} microseconds, {} so far", budget.count(), steps.count);
    }

    static void mergeStep(StepOutput& older, StepOutput& newer)
    {
        if (newer.status == StepStatus::Ok) {
            older.commands.insert(older.commands.end(), newer.commands.begin(), newer.commands.end());
            older.events.insert(older.events.end(), newer.events.begin(), newer.events.end());
            older.fresh = older.fresh || newer.fresh;
            older.wakeAt = newer.wakeAt;
            newer = std::move(older);
            return;
        }
        if (newer.status == StepStatus::Late) {
            newer = std::move(older);
            return;
        }
        newer.fresh = newer.fresh || older.fresh;
    }

    StepOutput stepRemote(std::uint64_t instance, const StepInput& input, std::chrono::microseconds budget,
                          std::string& lateLine)
    {
        std::shared_ptr<Remote> remote;
        {
            const std::scoped_lock lock(mutex);
            if (state != State::Ready || !channel) {
                return {.status = StepStatus::Failed};
            }
            const auto found = instances.find(instance);
            if (found == instances.end()) {
                return {.status = StepStatus::Failed};
            }
            remote = found->second;
        }
        const std::scoped_lock stepping(remote->stepMutex);
        std::unique_lock lock(mutex);
        if (remote->closing || state != State::Ready || !channel) {
            return {.status = StepStatus::Failed};
        }
        std::optional<StepOutput> carried;
        if (remote->pending != 0) {
            if (remote->pendingGeneration != generation) {
                stepAnswers.erase(remote->pending);
                remote->pending = 0;
            } else if (const auto answered = stepAnswers.find(remote->pending); answered != stepAnswers.end()) {
                carried = std::move(answered->second);
                stepAnswers.erase(answered);
                remote->pending = 0;
            } else {
                lateLine = noteLate(budget);
                return {.status = StepStatus::Late};
            }
        }
        if (carried && carried->status == StepStatus::Failed) {
            return std::move(*carried);
        }
        bool fresh = false;
        if (remote->generation != generation) {
            fresh = remote->opened;
            if (!openRemote(instance, *remote)) {
                lateLine = noteLate(budget);
                return carried ? std::move(*carried) : StepOutput{.status = StepStatus::Late};
            }
        }
        detail::WireWriter payload;
        payload.u64(instance);
        payload.u32(static_cast<std::uint32_t>(input.call));
        payload.u64(input.now);
        payload.u64(input.wakeAt);
        payload.event(input.event);
        payload.command(input.command);
        const std::uint64_t id = ++nextId;
        if (!channel->toHost().write(detail::Kind::InstanceCall, id, payload.bytes())) {
            lateLine = noteLate(budget);
            return carried ? std::move(*carried) : StepOutput{.status = StepStatus::Late};
        }
        remote->pending = id;
        remote->pendingGeneration = generation;
        outstanding.emplace(id, Steady::now());
        const std::uint64_t asked = generation;
        detail::signalWakeEvent(channel->toHostEvent());
        const Steady::time_point deadline = Steady::now() + budget;
        static_cast<void>(changed.wait_until(lock, deadline, [&] {
            return stepAnswers.contains(id) || state != State::Ready || !channel || remote->closing ||
                   generation != asked;
        }));
        StepOutput result;
        if (const auto answered = stepAnswers.find(id); answered != stepAnswers.end()) {
            result = std::move(answered->second);
            stepAnswers.erase(answered);
            remote->pending = 0;
        } else if (remote->closing) {
            remote->pending = 0;
            return {.status = StepStatus::Late};
        } else if (state != State::Ready || !channel || generation != asked) {
            remote->pending = 0;
            result = {.status = StepStatus::Failed};
        } else {
            lateLine = noteLate(budget);
            result = {.status = StepStatus::Late};
        }
        result.fresh = result.fresh || fresh;
        if (carried) {
            mergeStep(*carried, result);
        }
        return result;
    }

    struct TapRemote {
        std::uint32_t index = 0;
        TapOpen info;
        TapEvents events;
        std::shared_ptr<detail::TapSection> section;
        std::uint64_t generation = 0;
        bool opened = false;
        bool failed = false;
    };

    std::string openTapRemote(std::uint64_t id, TapRemote& remote)
    {
        if (state != State::Ready || !channel) {
            return "the extension is not running";
        }
        if (!process.valid()) {
            return "the extension has no process";
        }
        if (remote.section == nullptr) {
            return "the shared picture of the frame tap is gone";
        }
        remote.section->clear();
        detail::WireWriter checkPayload;
        checkPayload.u32(remote.index);
        checkPayload.text(remote.info.device);
        checkPayload.u32(remote.info.width);
        checkPayload.u32(remote.info.height);
        checkPayload.u32(remote.info.rotation);
        checkPayload.u64(0);
        checkPayload.u64(remote.section->bytes());
        if (!channel->toHost().hasRoomFor(checkPayload.bytes())) {
            return "the message ring to the extension is full";
        }
        std::uint64_t token = 0;
        if (!channel->sendHandle(process.peerHandle(), remote.section->mapping(), false, token)) {
            return "the frame tap's shared picture cannot be handed to the extension";
        }
        detail::WireWriter payload;
        payload.u32(remote.index);
        payload.text(remote.info.device);
        payload.u32(remote.info.width);
        payload.u32(remote.info.height);
        payload.u32(remote.info.rotation);
        payload.u64(token);
        payload.u64(remote.section->bytes());
        if (!channel->toHost().write(detail::Kind::TapOpen, id, payload.bytes())) {
            channel->discardSentHandle(process.peerHandle(), token);
            return "the message ring to the extension is full";
        }
        detail::signalWakeEvent(channel->toHostEvent());
        remote.generation = generation;
        remote.opened = true;
        return {};
    }

    [[nodiscard]] const Clock& clock() const noexcept { return options.clock != nullptr ? *options.clock : steady; }

    void run(const std::stop_token& stop)
    {
        while (!stop.stop_requested()) {
            detail::IpcHandle toApp = detail::kInvalidHandle;
            detail::IpcHandle running = detail::kInvalidHandle;
            {
                const std::scoped_lock lock(mutex);
                if (channel && process.valid()) {
                    toApp = channel->toAppEvent();
                    running = process.waitHandle();
                }
            }
            const bool active = detail::validHandle(toApp);
            const std::array<detail::WaitTarget, 3> waits{
                detail::WaitTarget{wake, true},
                detail::WaitTarget{toApp, true},
                detail::WaitTarget{running, false},
            };
            const std::span<const detail::WaitTarget> activeWaits(waits.data(), active ? 3 : 1);
            const detail::WaitOutcome waited =
                detail::waitAny(activeWaits, active ? std::optional<std::chrono::milliseconds>(kPollMs) : std::nullopt);
            if (stop.stop_requested()) {
                return;
            }
            if (!active) {
                continue;
            }
            drain(stop);
            if (waited == detail::WaitOutcome::Third) {
                exited();
                continue;
            }
            checkHang();
        }
    }

    void drain(const std::stop_token& stop)
    {
        for (;;) {
            if (stop.stop_requested()) {
                return;
            }
            detail::Message message;
            detail::ReadResult read = detail::ReadResult::Empty;
            {
                const std::scoped_lock lock(mutex);
                if (!channel) {
                    return;
                }
                read = channel->toApp().read(message);
                if (read == detail::ReadResult::Broken && process.valid()) {
                    stopReason = StopReason::ChannelBroken;
                    process.terminate();
                }
            }
            if (read != detail::ReadResult::Read) {
                return;
            }
            handle(message);
        }
    }

    [[nodiscard]] bool paced(Pace& pace)
    {
        if (options.container.empty()) {
            return true;
        }
        switch (pace.pass(Steady::now())) {
        case Pace::Verdict::Pass:
            return true;
        case Pace::Verdict::FirstDropped:
            if (options.log) {
                options.log(kWarning, "the DLL " + pace.overflow() + "; the ones over that are dropped");
            }
            return false;
        case Pace::Verdict::Dropped:
            return false;
        }
        return false;
    }

    [[nodiscard]] bool declaredTransport(std::string_view name) const
    {
        return std::ranges::find(info.transports, name, &TransportInfo::name) != info.transports.end();
    }

    [[nodiscard]] bool declaredSource(std::string_view name) const
    {
        return std::ranges::find(info.videoSources, name, &MediaInfo::name) != info.videoSources.end() ||
               std::ranges::find(info.audioSources, name, &MediaInfo::name) != info.audioSources.end();
    }

    void handle(const detail::Message& message)
    {
        detail::WireReader in(message.payload);
        switch (message.kind) {
        case detail::Kind::Ready: {
            ModuleInfo described;
            const bool readable = in.info(described) && in.done();
            bool restarted = false;
            bool late = false;
            std::uint64_t readyAs = 0;
            {
                const std::scoped_lock lock(mutex);
                if (state != State::Starting && state != State::Restarting) {
                    return;
                }
                if (!readable || (everReady && described != info)) {
                    giveUpAfterExit = true;
                    problem = "the DLL offered other touch methods or nodes after it started again";
                    if (process.valid()) {
                        stopReason = StopReason::CapabilityChanged;
                        process.terminate();
                    }
                } else {
                    restarted = everReady;
                    late = !everReady && started;
                    if (!everReady) {
                        info = std::move(described);
                    }
                    everReady = true;
                    state = State::Ready;
                    readyAs = ++generation;
                }
            }
            changed.notify_all();
            if (restarted && options.restarted) {
                options.restarted();
            }
            if (late && options.ready) {
                options.ready();
            }
            if (readyAs != 0) {
                {
                    const std::scoped_lock lock(mutex);
                    announced = std::max(announced, readyAs);
                }
                changed.notify_all();
            }
            return;
        }
        case detail::Kind::Failed: {
            std::string why;
            if (in.text(why, 4096)) {
                const std::scoped_lock lock(mutex);
                problem = why;
            }
            return;
        }
        case detail::Kind::Answer: {
            std::uint32_t status = 0;
            CallResult result;
            if (!in.u32(status) || status > static_cast<std::uint32_t>(CallStatus::Crashed) || !in.value(result.value) ||
                !in.text(result.problem, 4096)) {
                return;
            }
            result.status = static_cast<CallStatus>(status);
            {
                const std::scoped_lock lock(mutex);
                lastReply = Steady::now();
                if (const auto found = answers.find(message.id); found != answers.end()) {
                    found->second = std::move(result);
                }
                for (auto& entry : sights) {
                    if (entry.second.busy == message.id) {
                        entry.second.busy = 0;
                        entry.second.sent = false;
                    }
                }
            }
            changed.notify_all();
            return;
        }
        case detail::Kind::InstanceAnswer: {
            StepOutput result;
            if (!in.answer(result) || !in.done()) {
                result = StepOutput{.status = StepStatus::Failed};
            }
            {
                const std::scoped_lock lock(mutex);
                lastReply = Steady::now();
                outstanding.erase(message.id);
                const bool wanted = std::ranges::any_of(
                    instances, [id = message.id](const auto& entry) { return entry.second->pending == id; });
                if (wanted) {
                    stepAnswers.insert_or_assign(message.id, std::move(result));
                }
            }
            changed.notify_all();
            return;
        }
        case detail::Kind::TouchLost: {
            bool had = false;
            {
                const std::scoped_lock lock(mutex);
                had = sessions.erase(message.id) > 0;
            }
            if (had && options.touchLost) {
                options.touchLost(message.id);
            }
            return;
        }
        case detail::Kind::Log: {
            std::uint32_t level = 0;
            std::string text;
            if (in.u32(level) && in.text(text, 4096) && options.log && paced(linePace)) {
                options.log(static_cast<int>(std::min<std::uint32_t>(level, 2)), text);
            }
            return;
        }
        case detail::Kind::DevicesChanged: {
            std::string provider;
            if (in.text(provider, kMostNameBytes) && options.devicesChanged && paced(changePace)) {
                options.devicesChanged(provider);
            }
            return;
        }
        case detail::Kind::InputEvent: {
            std::string source;
            std::string slot;
            double x = 0.0;
            double y = 0.0;
            std::uint64_t at = 0;
            if (in.text(source, kMostInputNameBytes) && in.text(slot, kMostInputNameBytes) && in.f64(x) && in.f64(y) &&
                in.u64(at) && in.done() && options.input && paced(inputPace)) {
                options.input(source, slot, x, y, at);
            }
            return;
        }
        case detail::Kind::Event: {
            std::string topic;
            std::string json;
            if (in.text(topic, kMostTopicBytes) && in.text(json, kMostEventBytes) && validTopic(topic) &&
                !reservedTopic(topic) && options.event &&
                (options.container.empty() || (validUtf8(json) && nlohmann::json::accept(json)))) {
                options.event(topic, json);
            }
            return;
        }
        case detail::Kind::Subscribe: {
            std::string topic;
            std::uint32_t on = 0;
            if (!in.text(topic, kMostTopicBytes) || !in.u32(on) || !in.done() || !appTopic(topic)) {
                return;
            }
            const std::scoped_lock lock(mutex);
            if (on != 0) {
                heard.insert(std::move(topic));
            } else {
                heard.erase(topic);
            }
            return;
        }
        case detail::Kind::Notify: {
            std::string title;
            std::string text;
            if (in.text(title, 1024) && in.text(text, 4096) && options.notify && paced(noticePace)) {
                options.notify(title, text);
            }
            return;
        }
        case detail::Kind::JobUpdate: {
            std::uint32_t type = 0;
            double fraction = 0.0;
            std::uint32_t level = 0;
            std::string text;
            if (!in.u32(type) || !in.f64(fraction) || !in.u32(level) ||
                !in.text(text, type == 2 ? kMostJobOutputBytes : kMostJobLineBytes) || !validUtf8(text)) {
                return;
            }
            JobEvents events;
            {
                const std::scoped_lock lock(mutex);
                const auto found = jobs.find(message.id);
                if (found == jobs.end()) {
                    return;
                }
                events = found->second;
            }
            if (type == 0 && events.progress) {
                events.progress(fraction >= 0.0 && fraction <= 1.0 ? fraction : -1.0, std::move(text));
            } else if (type == 1 && events.log) {
                events.log(static_cast<int>(std::min<std::uint32_t>(level, 2)), std::move(text));
            } else if (type == 2 && events.output) {
                events.output(std::move(text));
            }
            return;
        }
        case detail::Kind::JobDone: {
            std::uint32_t worked = 0;
            std::string text;
            const bool readable = in.u32(worked) && in.text(text, kMostJobResultBytes);
            JobEvents events;
            bool stopped = false;
            {
                const std::scoped_lock lock(mutex);
                const auto found = jobs.find(message.id);
                if (found == jobs.end()) {
                    return;
                }
                events = std::move(found->second);
                jobs.erase(found);
                stopped = closing;
            }
            if (events.done) {
                const bool succeeded = readable && worked != 0;
                if (!succeeded && stopped) {
                    events.done(false, "the extension stopped before the job ended");
                } else {
                    events.done(succeeded, readable ? std::move(text) : std::string("the job's end was damaged"));
                }
            }
            return;
        }
        case detail::Kind::Claim: {
            std::string resource;
            std::uint32_t wait = 0;
            std::uint64_t launch = 0;
            {
                const std::scoped_lock lock(mutex);
                launch = launches;
            }
            if (!in.text(resource, kMostResourceBytes) || !in.u32(wait) || !in.done() || !validResource(resource)) {
                answerClaim(message.id, resource, ClaimResult::BadArgument, launch);
                return;
            }
            if (!options.claim) {
                answerClaim(message.id, resource, ClaimResult::Unsupported, launch);
                return;
            }
            options.claim(resource, wait != 0,
                          [link = claimLink, id = message.id, resource, launch](ClaimResult result) {
                              const std::scoped_lock lock(link->mutex);
                              if (link->impl != nullptr) {
                                  link->impl->answerClaim(id, resource, result, launch);
                              }
                          });
            return;
        }
        case detail::Kind::Release: {
            std::string resource;
            if (!in.text(resource, kMostResourceBytes) || !in.done() || !validResource(resource)) {
                return;
            }
            {
                const std::scoped_lock lock(mutex);
                held.erase(resource);
            }
            if (options.release) {
                options.release(resource);
            }
            return;
        }
        case detail::Kind::ServiceCall: {
            std::string service;
            std::string json;
            std::uint64_t launch = 0;
            {
                const std::scoped_lock lock(mutex);
                launch = launches;
            }
            if (!in.text(service, kMostServiceTargetBytes) || !in.text(json, kMostServiceBytes) || !in.done()) {
                answerService(message.id, {ServiceStatus::BadArgument, "the call to the service was damaged"}, launch);
                return;
            }
            if (!options.callService) {
                answerService(message.id, {}, launch);
                return;
            }
            options.callService(service, json, [link = claimLink, id = message.id, launch](ServiceResult result) {
                const std::scoped_lock lock(link->mutex);
                if (link->impl != nullptr) {
                    link->impl->answerService(id, result, launch);
                }
            });
            return;
        }
        case detail::Kind::TransportChanged: {
            std::string transport;
            if (!in.text(transport, kMostNameBytes) || !in.done() || !declaredTransport(transport) ||
                !options.transportChanged || !paced(transportPace)) {
                return;
            }
            options.transportChanged(transport);
            return;
        }
        case detail::Kind::StreamOpened: {
            const std::shared_ptr<const StreamEvents> events = eventsOf(message.id);
            if (events != nullptr && events->opened) {
                events->opened();
            }
            return;
        }
        case detail::Kind::StreamData: {
            const std::shared_ptr<const StreamEvents> events = eventsOf(message.id);
            if (events != nullptr && events->data) {
                events->data(message.payload);
            }
            detail::WireWriter taken;
            taken.u32(static_cast<std::uint32_t>(message.payload.size()));
            const std::scoped_lock lock(mutex);
            if (channel && channel->toHost().write(detail::Kind::StreamTaken, message.id, taken.bytes())) {
                detail::signalWakeEvent(channel->toHostEvent());
            }
            return;
        }
        case detail::Kind::StreamSent: {
            std::uint32_t size = 0;
            if (!in.u32(size) || !in.done()) {
                return;
            }
            std::shared_ptr<const StreamEvents> events;
            {
                const std::scoped_lock lock(mutex);
                const auto found = streams.find(message.id);
                if (found == streams.end()) {
                    return;
                }
                found->second.unsent -= std::min<std::size_t>(found->second.unsent, size);
                if (found->second.waiting) {
                    found->second.waiting = false;
                    events = found->second.events;
                }
            }
            if (events != nullptr && events->writable) {
                events->writable();
            }
            return;
        }
        case detail::Kind::StreamClosed: {
            std::string reason;
            if (!in.text(reason, kMostReasonBytes)) {
                reason.clear();
            }
            std::shared_ptr<const StreamEvents> events;
            {
                const std::scoped_lock lock(mutex);
                const auto found = streams.find(message.id);
                if (found == streams.end()) {
                    return;
                }
                events = std::move(found->second.events);
                streams.erase(found);
            }
            if (events->closed) {
                events->closed(std::move(reason));
            }
            return;
        }
        case detail::Kind::MediaRing:
            adoptRing(message.id, in);
            return;
        case detail::Kind::StreamEnded: {
            std::string why;
            if (!in.text(why, 4096)) {
                return;
            }
            std::shared_ptr<detail::StreamBox> source;
            std::shared_ptr<detail::SinkBox> sink;
            {
                const std::scoped_lock lock(mutex);
                if (const auto found = sources.find(message.id); found != sources.end()) {
                    source = found->second;
                }
                if (const auto found = sinks.find(message.id); found != sinks.end()) {
                    sink = found->second;
                }
            }
            if (source != nullptr) {
                source->end(why);
            }
            if (sink != nullptr) {
                sink->end(why);
            }
            return;
        }
        case detail::Kind::SourcesChanged: {
            std::string source;
            if (in.text(source, kMostNameBytes) && declaredSource(source) && options.sourcesChanged &&
                paced(sourcePace)) {
                options.sourcesChanged(source);
            }
            return;
        }
        case detail::Kind::TapOverlay: {
            std::vector<Shape> shapes;
            if (!in.shapes(shapes) || !in.done()) {
                return;
            }
            std::erase_if(shapes, [](const Shape& shape) { return !drawable(shape); });
            std::function<void(std::vector<Shape>)> overlay;
            {
                const std::scoped_lock lock(mutex);
                const auto found = taps.find(message.id);
                if (found == taps.end() || found->second.generation != generation) {
                    return;
                }
                overlay = found->second.events.overlay;
            }
            if (overlay) {
                overlay(uniqueShapes(std::move(shapes)));
            }
            return;
        }
        case detail::Kind::TapFailed: {
            std::string why;
            if (!in.text(why, 4096) || why.empty()) {
                why = "the frame tap did not start";
            }
            std::function<void(std::string)> failed;
            {
                const std::scoped_lock lock(mutex);
                const auto found = taps.find(message.id);
                if (found == taps.end()) {
                    return;
                }
                found->second.failed = true;
                failed = found->second.events.failed;
            }
            if (failed) {
                failed(std::move(why));
            }
            return;
        }
        case detail::Kind::StoreCall: {
            std::string key;
            std::uint32_t setting = 0;
            std::uint32_t has = 0;
            std::string json;
            std::uint64_t launch = 0;
            {
                const std::scoped_lock lock(mutex);
                launch = launches;
            }
            if (!in.text(key, detail::kMostStoreKeyBytes) || !in.u32(setting) || !in.u32(has) ||
                !in.text(json, kMostServiceBytes) || !in.done()) {
                answerStore(message.id, {ServiceStatus::BadArgument, std::nullopt}, launch);
                return;
            }
            if (!store) {
                answerStore(message.id, {}, launch);
                return;
            }
            if (setting == 0) {
                std::optional<std::string> found = store->get(key);
                answerStore(message.id,
                            found && found->size() > kMostServiceBytes
                                ? StoreReply{ServiceStatus::Failed, std::nullopt}
                                : StoreReply{ServiceStatus::Ok, std::move(found)},
                            launch);
                return;
            }
            const std::optional<std::string_view> value =
                has != 0 ? std::optional<std::string_view>(std::string_view(json)) : std::nullopt;
            ServiceStatus status = ServiceStatus::Failed;
            switch (store->set(key, value)) {
            case detail::StoreResult::Ok:
                status = ServiceStatus::Ok;
                break;
            case detail::StoreResult::BadArgument:
            case detail::StoreResult::Full:
                status = ServiceStatus::BadArgument;
                break;
            case detail::StoreResult::Unavailable:
                status = ServiceStatus::Unsupported;
                break;
            case detail::StoreResult::Unreadable:
            case detail::StoreResult::Failed:
                status = ServiceStatus::Failed;
                break;
            }
            answerStore(message.id, {status, std::nullopt}, launch);
            return;
        }
        case detail::Kind::DeviceCall: {
            std::string request;
            std::string json;
            std::uint64_t launch = 0;
            {
                const std::scoped_lock lock(mutex);
                launch = launches;
            }
            if (!in.text(request, kMostNameBytes) || !in.text(json, kMostServiceBytes) || !in.done()) {
                answerDevice(message.id, {ServiceStatus::BadArgument, "the call to the device was damaged"}, launch);
                return;
            }
            if (!options.device) {
                answerDevice(message.id, {ServiceStatus::Unsupported, "GameScrcpy does not reach devices here"},
                             launch);
                return;
            }
            options.device(request, json, [link = claimLink, id = message.id, launch](ServiceResult result) {
                const std::scoped_lock lock(link->mutex);
                if (link->impl != nullptr) {
                    link->impl->answerDevice(id, result, launch);
                }
            });
            return;
        }
        default:
            return;
        }
    }

    void answerStore(std::uint64_t id, const StoreReply& reply, std::uint64_t launch)
    {
        const std::scoped_lock lock(mutex);
        if (launch != launches || !channel) {
            return;
        }
        detail::WireWriter out;
        out.u32(static_cast<std::uint32_t>(reply.status));
        out.u32(reply.value ? 1U : 0U);
        out.text(reply.value ? std::string_view(*reply.value) : std::string_view());
        if (channel->toHost().write(detail::Kind::StoreAnswer, id, out.bytes())) {
            detail::signalWakeEvent(channel->toHostEvent());
        }
    }

    void answerDevice(std::uint64_t id, const ServiceResult& result, std::uint64_t launch)
    {
        const std::scoped_lock lock(mutex);
        if (id == 0 || launch != launches || !channel) {
            return;
        }
        const bool fits = result.text.size() <= kMostServiceBytes;
        detail::WireWriter out;
        out.u32(static_cast<std::uint32_t>(fits ? result.status : ServiceStatus::Failed));
        out.text(fits ? std::string_view(result.text) : std::string_view("the answer of the device is too large"));
        if (channel->toHost().write(detail::Kind::DeviceAnswer, id, out.bytes())) {
            detail::signalWakeEvent(channel->toHostEvent());
        }
    }

    void answerService(std::uint64_t id, const ServiceResult& result, std::uint64_t launch)
    {
        const std::scoped_lock lock(mutex);
        if (launch != launches || !channel) {
            return;
        }
        const bool fits = result.text.size() <= kMostServiceBytes;
        detail::WireWriter out;
        out.u32(static_cast<std::uint32_t>(fits ? result.status : ServiceStatus::Failed));
        out.text(fits ? std::string_view(result.text) : std::string_view("GS-API-148 the answer is larger than 252 KiB"));
        if (channel->toHost().write(detail::Kind::ServiceAnswer, id, out.bytes())) {
            detail::signalWakeEvent(channel->toHostEvent());
        }
    }

    std::shared_ptr<const StreamEvents> eventsOf(std::uint64_t id)
    {
        const std::scoped_lock lock(mutex);
        const auto found = streams.find(id);
        return found == streams.end() ? nullptr : found->second.events;
    }

    void failStreams(const std::string& why)
    {
        std::map<std::uint64_t, Stream> ended;
        {
            const std::scoped_lock lock(mutex);
            ended.swap(streams);
        }
        for (const auto& [id, stream] : ended) {
            if (stream.events->closed) {
                stream.events->closed(why);
            }
        }
    }

    void adoptRing(std::uint64_t id, detail::WireReader& in)
    {
        std::uint32_t kind = 0;
        std::uint64_t capacity = 0;
        std::uint64_t remote = 0;
        if (!in.u32(kind) || kind > static_cast<std::uint32_t>(MediaKind::Audio) || !in.u64(capacity) ||
            !in.u64(remote) || !in.done()) {
            return;
        }
        std::shared_ptr<detail::StreamBox> box;
        detail::IpcHandle local = detail::kInvalidHandle;
        {
            const std::scoped_lock lock(mutex);
            if (!channel || !process.valid()) {
                return;
            }
            local = channel->receiveHandle(process.peerHandle(), remote);
            const auto found = sources.find(id);
            if (found == sources.end()) {
                detail::closeHandle(local);
                return;
            }
            box = found->second;
        }
        const auto bytes = static_cast<std::size_t>(capacity);
        bool adopted = false;
        if (detail::validHandle(local) && kind == static_cast<std::uint32_t>(MediaKind::Video)) {
            if (std::shared_ptr<detail::FrameRing> ring = detail::FrameRing::adopt(local, bytes)) {
                box->adoptFrames(std::move(ring));
                adopted = true;
            }
        } else if (detail::validHandle(local)) {
            if (std::shared_ptr<detail::SoundRing> ring = detail::SoundRing::adopt(local, bytes)) {
                box->adoptSounds(std::move(ring));
                adopted = true;
            }
        }
        if (!adopted) {
            box->end("the extension's process could not share the picture or the sound");
        }
    }

    void endStreams(const std::string& why)
    {
        std::map<std::uint64_t, std::shared_ptr<detail::StreamBox>> open;
        std::map<std::uint64_t, std::shared_ptr<detail::SinkBox>> sending;
        {
            const std::scoped_lock lock(mutex);
            open.swap(sources);
            sending.swap(sinks);
        }
        for (const auto& [id, box] : open) {
            box->end(why);
        }
        for (const auto& [id, box] : sending) {
            box->end(why);
        }
    }

    void answerClaim(std::uint64_t id, const std::string& resource, ClaimResult result, std::uint64_t launch)
    {
        bool stale = false;
        {
            const std::scoped_lock lock(mutex);
            stale = launch != launches || !channel;
            if (!stale) {
                if (result == ClaimResult::Claimed) {
                    held.insert(resource);
                }
                detail::WireWriter out;
                out.u32(static_cast<std::uint32_t>(result));
                if (channel->toHost().write(detail::Kind::ClaimAnswer, id, out.bytes())) {
                    detail::signalWakeEvent(channel->toHostEvent());
                }
            }
        }
        if (stale && result == ClaimResult::Claimed && options.release) {
            options.release(resource);
        }
    }

    void failJobs(const std::string& why)
    {
        std::map<std::uint64_t, JobEvents> ended;
        {
            const std::scoped_lock lock(mutex);
            ended.swap(jobs);
        }
        for (auto& [id, events] : ended) {
            if (events.done) {
                events.done(false, why);
            }
        }
    }

    void exited()
    {
        endStreams("the extension's process stopped");
        std::vector<std::uint64_t> lost;
        bool restart = false;
        bool gaveUp = false;
        bool failedLate = false;
        bool sessionEnded = false;
        std::string why;
        std::set<std::string> dropped;
        std::vector<std::function<void(std::vector<Shape>)>> cleared;
        std::uint32_t code = 0;
        {
            const std::scoped_lock lock(mutex);
            if (process.valid()) {
                code = process.exitCode();
                process.close();
            }
            channel.reset();
            dropped.swap(held);
            heard.clear();
            for (auto& entry : sights) {
                if (entry.second.sent) {
                    entry.second.busy = 0;
                    entry.second.sent = false;
                }
            }
            if (closing || state == State::Stopped) {
                stepAnswers.clear();
                changed.notify_all();
                return;
            }
            for (auto& [id, tap] : taps) {
                tap.opened = false;
                if (tap.events.overlay) {
                    cleared.push_back(tap.events.overlay);
                }
            }
            for (auto& [id, answer] : answers) {
                if (!answer) {
                    answer = CallResult{CallStatus::Crashed, {}, "the extension's process stopped while the node ran"};
                }
            }
            outstanding.clear();
            stepAnswers.clear();
            lost.assign(sessions.begin(), sessions.end());
            sessions.clear();
            if (!everReady) {
                state = State::Stopped;
                if (problem.empty()) {
                    problem = "gs-exthost stopped before the extension was ready";
                }
                failedLate = started;
                why = problem;
            } else if (detail::HostProcess::isSessionEndExit(code)) {
                state = State::Stopped;
                problem = std::format("the system ended the extension's process (exit {:#010x})", code);
                sessionEnded = true;
            } else {
                ++crashCount;
                const Microseconds now = clock().now();
                crashTimes.push_back(now);
                while (crashTimes.size() > static_cast<std::size_t>(std::max(options.crashLimit, 1))) {
                    crashTimes.pop_front();
                }
                gaveUp = giveUpAfterExit || (static_cast<int>(crashTimes.size()) >= options.crashLimit &&
                                             now - crashTimes.front() < options.crashWindow);
                if (gaveUp && problem.empty()) {
                    problem = "the DLL stopped working " + std::to_string(crashTimes.size()) + " times within a minute";
                }
                state = gaveUp ? State::Stopped : State::Restarting;
                restart = !gaveUp;
            }
        }
        changed.notify_all();
        for (const auto& overlay : cleared) {
            overlay({});
        }
        if (options.crashed && !sessionEnded) {
            options.crashed(static_cast<std::uint32_t>(code), stopReason.load());
        }
        if (options.release) {
            for (const std::string& resource : dropped) {
                options.release(resource);
            }
        }
        for (const std::uint64_t session : lost) {
            if (options.touchLost) {
                options.touchLost(session);
            }
        }
        failJobs("the extension's process stopped before the job ended");
        failStreams("the extension's process stopped");
        if (failedLate && options.notReady) {
            options.notReady(why);
        }
        if (gaveUp && options.stopped) {
            options.stopped();
        }
        if (restart) {
            relaunch();
        }
    }

    void relaunch()
    {
        std::string why;
        HostedOptions current;
        {
            const std::scoped_lock lock(mutex);
            current = options;
        }
        std::optional<Instance> instance = launch(current, why);
        bool failed = false;
        {
            const std::scoped_lock lock(mutex);
            if (closing) {
                if (instance) {
                    stopReason = StopReason::Closing;
                    instance->process.terminate();
                    instance->process.close();
                }
                return;
            }
            if (!instance) {
                state = State::Stopped;
                problem = why;
                failed = true;
            } else {
                channel = std::move(instance->channel);
                process = std::move(instance->process);
                launchedAt = Steady::now();
                lastReply = launchedAt;
                ++launches;
            }
        }
        if (failed) {
            changed.notify_all();
            if (options.stopped) {
                options.stopped();
            }
        }
    }

    void checkHang()
    {
        bool stuck = false;
        {
            const std::scoped_lock lock(mutex);
            const Steady::time_point now = Steady::now();
            if ((state == State::Starting || state == State::Restarting) && now - launchedAt > options.startLimit) {
                stuck = true;
            }
            if (!stuck && !outstanding.empty() && now - lastReply > options.hangLimit) {
                stuck = std::ranges::any_of(outstanding,
                                            [&](const auto& entry) { return now - entry.second > options.hangLimit; });
            }
            if (stuck && process.valid()) {
                stopReason = StopReason::Hang;
                process.terminate();
            }
        }
        if (stuck && options.log) {
            options.log(kWarning, std::format("the extension did not answer for {} ms and its process was stopped",
                                              options.hangLimit.count()));
        }
    }

    CallResult ask(detail::Kind kind, const detail::WireWriter& payload, std::string_view what,
                   std::optional<std::chrono::milliseconds> limit = std::nullopt)
    {
        std::unique_lock lock(mutex);
        const std::chrono::milliseconds budget = limit.value_or(options.budget);
        if (state != State::Ready || !channel) {
            return {CallStatus::Unavailable, {},
                    state == State::Stopped ? "the extension stopped working and was turned off"
                                            : "the extension is starting again"};
        }
        const std::uint64_t id = ++nextId;
        if (!channel->toHost().write(kind, id, payload.bytes())) {
            return {CallStatus::Unavailable, {}, "the extension's process is too busy to take the request"};
        }
        answers.emplace(id, std::nullopt);
        detail::signalWakeEvent(channel->toHostEvent());
        const bool answered = changed.wait_for(lock, budget, [this, id] { return answers.at(id).has_value(); });
        CallResult result = answered ? std::move(*answers.at(id))
                                     : CallResult{CallStatus::TooSlow, {},
                                                  std::string(what) + " did not answer within " +
                                                      std::to_string(budget.count()) + " ms"};
        answers.erase(id);
        return result;
    }

    HostedOptions options;
    SteadyClock steady;
    mutable std::mutex mutex;
    mutable std::condition_variable changed;
    State state = State::Starting;
    bool everReady = false;
    bool closing = false;
    bool giveUpAfterExit = false;
    std::atomic<StopReason> stopReason{StopReason::Exited};
    bool started = false;
    std::string problem;
    std::optional<detail::Channel> channel;
    detail::HostProcess process;
    std::optional<detail::ModuleStore> store;
    Pace linePace{kPaceWindow, kMostContainedLines,
                  std::format("logged more than {} lines in a second", kMostContainedLines)};
    Pace noticePace{kNoticeWindow, kMostContainedNotices,
                    std::format("showed more than {} notices within {} seconds", kMostContainedNotices,
                                kNoticeWindow.count())};
    Pace changePace{kPaceWindow, kMostContainedDeviceChanges,
                    std::format("said more than {} times in a second that its devices changed",
                                kMostContainedDeviceChanges)};
    Pace transportPace{kPaceWindow, kMostContainedTransportChanges,
                       std::format("said more than {} times in a second that its transports changed",
                                   kMostContainedTransportChanges)};
    Pace sourcePace{kPaceWindow, kMostContainedSourceChanges,
                    std::format("said more than {} times in a second that its sources changed",
                                kMostContainedSourceChanges)};
    Pace inputPace{kPaceWindow, kMostContainedInputs,
                   std::format("sent more than {} input events in a second", kMostContainedInputs)};
    detail::IpcHandle wake = detail::kInvalidHandle;
    Steady::time_point launchedAt = Steady::now();
    Steady::time_point lastReply = Steady::now();
    ModuleInfo info;
    std::uint64_t nextId = 0;
    std::map<std::uint64_t, std::optional<CallResult>> answers;
    std::map<std::uint64_t, Steady::time_point> outstanding;
    std::set<std::uint64_t> sessions;
    std::deque<Microseconds> crashTimes;
    int crashCount = 0;
    std::map<std::uint64_t, StepOutput> stepAnswers;
    std::uint64_t generation = 0;
    std::uint64_t announced = 0;
    detail::StepWatch steps;
    detail::StepWatch slowCalls;
    std::uint64_t nextInstance = 0;
    std::map<std::uint64_t, std::shared_ptr<Remote>> instances;
    std::map<std::uint64_t, JobEvents> jobs;
    struct Stream {
        std::shared_ptr<const StreamEvents> events;
        std::size_t unsent = 0;
        bool waiting = false;
    };
    std::map<std::uint64_t, Stream> streams;
    struct ClaimLink {
        std::mutex mutex;
        Impl* impl = nullptr;
    };
    std::shared_ptr<ClaimLink> claimLink = std::make_shared<ClaimLink>();
    std::set<std::string> held;
    std::uint64_t launches = 0;
    std::set<std::string, std::less<>> heard;
    std::map<std::uint64_t, std::shared_ptr<detail::StreamBox>> sources;
    std::map<std::uint64_t, std::shared_ptr<detail::SinkBox>> sinks;
    std::map<std::uint64_t, TapRemote> taps;
    std::uint64_t nextTap = 0;
    struct Sight {
        std::shared_ptr<detail::ImageSection> section;
        std::optional<std::uint64_t> sentTo;
        std::uint64_t busy = 0;
        bool sent = false;
    };
    std::map<std::size_t, Sight> sights;
    std::jthread reader;
};

HostedModule::HostedModule(std::unique_ptr<Impl> impl) noexcept
    : m_impl(std::move(impl))
{
}

HostedModule::~HostedModule() = default;

std::unique_ptr<HostedModule> HostedModule::start(HostedOptions options, std::string& problem)
{
    auto impl = std::make_unique<Impl>(std::move(options));
    std::string why;
    std::optional<Instance> instance = launch(impl->options, why);
    if (!instance) {
        problem = why;
        return nullptr;
    }
    impl->channel = std::move(instance->channel);
    impl->process = std::move(instance->process);
    impl->launchedAt = Steady::now();
    Impl* raw = impl.get();
    impl->reader = std::jthread([raw](const std::stop_token& stop) { raw->run(stop); });
    {
        std::unique_lock lock(impl->mutex);
        impl->changed.wait_for(lock, std::min(impl->options.readyWait, impl->options.startLimit),
                               [raw] { return raw->state != Impl::State::Starting; });
        if (impl->state == Impl::State::Stopped) {
            why = impl->problem.empty() ? std::string("the DLL did not get ready in time") : impl->problem;
        } else {
            impl->started = true;
        }
    }
    if (!why.empty()) {
        problem = why;
        return nullptr;
    }
    return std::unique_ptr<HostedModule>(new HostedModule(std::move(impl)));
}

const ModuleInfo& HostedModule::info() const noexcept
{
    return m_impl->info;
}

CallResult HostedModule::call(std::size_t node, std::span<const Value> arguments)
{
    Impl& d = *m_impl;
    if (node >= d.info.nodes.size()) {
        return {CallStatus::Unavailable, {}, "the DLL has no such node"};
    }
    const NodeInfo& declared = d.info.nodes[node];
    if (arguments.size() != declared.params.size()) {
        return {CallStatus::BadArgument, {},
                "the node takes " + std::to_string(declared.params.size()) + " values, not " +
                    std::to_string(arguments.size())};
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(node));
    payload.u32(static_cast<std::uint32_t>(arguments.size()));
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        if (const std::string problem = checkValue(arguments[index], declared.params[index]); !problem.empty()) {
            return {CallStatus::BadArgument, {}, "value " + std::to_string(index + 1) + ": " + problem};
        }
        payload.value(arguments[index]);
    }
    std::unique_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel) {
        return {CallStatus::Unavailable, {},
                d.state == Impl::State::Stopped ? "the extension stopped working and was turned off"
                                                : "the extension is starting again"};
    }
    const std::uint64_t id = ++d.nextId;
    if (!d.channel->toHost().write(detail::Kind::Call, id, payload.bytes())) {
        return {CallStatus::Unavailable, {}, "the extension's process is too busy to take the call"};
    }
    d.answers.emplace(id, std::nullopt);
    detail::signalWakeEvent(d.channel->toHostEvent());
    const bool answered = d.changed.wait_for(lock, d.options.budget, [&d, id] { return d.answers.at(id).has_value(); });
    CallResult result =
        answered ? std::move(*d.answers.at(id))
                 : CallResult{CallStatus::TooSlow, {},
                              "the node did not answer within " + std::to_string(d.options.budget.count()) + " ms"};
    d.answers.erase(id);
    std::string slowLine;
    if (!answered && d.slowCalls.note(Steady::now(), kLateStepLogWindow)) {
        slowLine = std::format("a node did not answer within {} ms, {} so far", d.options.budget.count(),
                               d.slowCalls.count);
    }
    lock.unlock();
    if (!slowLine.empty() && d.options.log) {
        d.options.log(kWarning, slowLine);
    }
    return result;
}

std::uint64_t HostedModule::openTouch(std::size_t method, std::string_view device, std::string_view options)
{
    Impl& d = *m_impl;
    if (method >= d.info.touchMethods.size() || device.size() > kMostDeviceBytes ||
        options.size() > kMostOptionBytes) {
        return 0;
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(method));
    payload.text(device);
    payload.text(options.empty() ? std::string_view("{}") : options);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel) {
        return 0;
    }
    const std::uint64_t id = ++d.nextId;
    if (!d.channel->toHost().write(detail::Kind::TouchOpen, id, payload.bytes())) {
        return 0;
    }
    d.sessions.insert(id);
    detail::signalWakeEvent(d.channel->toHostEvent());
    return id;
}

bool HostedModule::touch(std::uint64_t session, const TouchFrame& frame)
{
    Impl& d = *m_impl;
    detail::WireWriter payload;
    payload.u32(frame.rotation & 3U);
    const std::size_t count = std::min(frame.contacts.size(), kMostContacts);
    payload.u32(static_cast<std::uint32_t>(count));
    for (std::size_t index = 0; index < count; ++index) {
        payload.contact(frame.contacts[index]);
    }
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.sessions.contains(session) ||
        !d.channel->toHost().write(detail::Kind::TouchFrame, session, payload.bytes())) {
        return false;
    }
    detail::signalWakeEvent(d.channel->toHostEvent());
    return true;
}

bool HostedModule::key(std::uint64_t session, const KeyEvent& key)
{
    Impl& d = *m_impl;
    detail::WireWriter payload;
    payload.u32(key.keycode);
    payload.u32(key.down ? 1U : 0U);
    payload.u32(key.repeat);
    payload.u32(key.meta);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.sessions.contains(session) ||
        !d.channel->toHost().write(detail::Kind::TouchKey, session, payload.bytes())) {
        return false;
    }
    detail::signalWakeEvent(d.channel->toHostEvent());
    return true;
}

bool HostedModule::text(std::uint64_t session, std::string_view utf8)
{
    Impl& d = *m_impl;
    if (utf8.empty() || utf8.size() > kMostTextBytes || !validUtf8(utf8)) {
        return false;
    }
    detail::WireWriter payload;
    payload.text(utf8);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.sessions.contains(session) ||
        !d.channel->toHost().write(detail::Kind::TouchText, session, payload.bytes())) {
        return false;
    }
    detail::signalWakeEvent(d.channel->toHostEvent());
    return true;
}

bool HostedModule::mouse(std::uint64_t session, const MouseEvent& mouse)
{
    Impl& d = *m_impl;
    detail::WireWriter payload;
    payload.u32(mouse.buttons);
    payload.u32(static_cast<std::uint32_t>(mouse.dx));
    payload.u32(static_cast<std::uint32_t>(mouse.dy));
    payload.u32(static_cast<std::uint32_t>(mouse.wheel));
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.sessions.contains(session) ||
        !d.channel->toHost().write(detail::Kind::TouchMouse, session, payload.bytes())) {
        return false;
    }
    detail::signalWakeEvent(d.channel->toHostEvent());
    return true;
}

bool HostedModule::gamepad(std::uint64_t session, const PadEvent& pad)
{
    Impl& d = *m_impl;
    detail::WireWriter payload;
    payload.u32(pad.buttons);
    payload.u32(pad.hat);
    payload.u32(static_cast<std::uint32_t>(pad.leftX));
    payload.u32(static_cast<std::uint32_t>(pad.leftY));
    payload.u32(static_cast<std::uint32_t>(pad.rightX));
    payload.u32(static_cast<std::uint32_t>(pad.rightY));
    payload.u32(pad.leftTrigger);
    payload.u32(pad.rightTrigger);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.sessions.contains(session) ||
        !d.channel->toHost().write(detail::Kind::TouchPad, session, payload.bytes())) {
        return false;
    }
    detail::signalWakeEvent(d.channel->toHostEvent());
    return true;
}

void HostedModule::closeTouch(std::uint64_t session)
{
    Impl& d = *m_impl;
    const std::scoped_lock lock(d.mutex);
    if (d.sessions.erase(session) > 0 && d.channel && d.channel->toHost().write(detail::Kind::TouchClose, session, {})) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

bool HostedModule::working() const noexcept
{
    const std::scoped_lock lock(m_impl->mutex);
    return m_impl->state != Impl::State::Stopped;
}

std::uint64_t HostedModule::openInstance(InstanceKind kind, std::size_t index, std::string_view params,
                                         std::uint64_t seed)
{
    Impl& d = *m_impl;
    const std::size_t count = kind == InstanceKind::Attachment ? d.info.attachments.size() : d.info.behaviors.size();
    if (index >= count || params.size() > kMostParamBytes) {
        return 0;
    }
    const std::scoped_lock lock(d.mutex);
    if (d.state == Impl::State::Stopped) {
        return 0;
    }
    const std::uint64_t id = ++d.nextInstance;
    std::shared_ptr<Impl::Remote> remote = std::make_shared<Impl::Remote>();
    remote->kind = kind;
    remote->index = static_cast<std::uint32_t>(index);
    remote->params = params.empty() ? std::string("{}") : std::string(params);
    remote->seed = seed;
    d.instances.emplace(id, remote);
    if (d.openRemote(id, *remote)) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
    return id;
}

StepOutput HostedModule::step(std::uint64_t instance, const StepInput& input, std::chrono::microseconds budget)
{
    Impl& d = *m_impl;
    std::string lateLine;
    StepOutput result = d.stepRemote(instance, input, budget, lateLine);
    if (!lateLine.empty() && d.options.log) {
        d.options.log(kWarning, lateLine);
    }
    return result;
}

void HostedModule::resetInstance(std::uint64_t instance)
{
    Impl& d = *m_impl;
    const std::scoped_lock lock(d.mutex);
    const auto found = d.instances.find(instance);
    if (found == d.instances.end() || found->second->generation != d.generation ||
        d.state != Impl::State::Ready || !d.channel) {
        return;
    }
    std::shared_ptr<Impl::Remote>& remote = found->second;
    if (remote->pending != 0) {
        d.stepAnswers.erase(remote->pending);
        remote->pending = 0;
    }
    if (d.channel->toHost().write(detail::Kind::InstanceReset, instance, {})) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

void HostedModule::closeInstance(std::uint64_t instance)
{
    Impl& d = *m_impl;
    const std::scoped_lock lock(d.mutex);
    const auto found = d.instances.find(instance);
    if (found == d.instances.end()) {
        return;
    }
    std::shared_ptr<Impl::Remote> remote = found->second;
    remote->closing = true;
    if (remote->pending != 0) {
        d.stepAnswers.erase(remote->pending);
        remote->pending = 0;
    }
    const bool live = remote->generation == d.generation && d.state == Impl::State::Ready && d.channel;
    d.instances.erase(found);
    d.changed.notify_all();
    if (live && d.channel->toHost().write(detail::Kind::InstanceClose, instance, {})) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

std::uint64_t HostedModule::lateSteps() const noexcept
{
    const std::scoped_lock lock(m_impl->mutex);
    return m_impl->steps.count;
}

std::uint64_t HostedModule::startJob(std::size_t job, std::string_view args, JobEvents events)
{
    Impl& d = *m_impl;
    if (job >= d.info.jobs.size() || args.size() > kMostParamBytes) {
        return 0;
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(job));
    payload.text(args.empty() ? std::string_view("{}") : args);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || d.jobs.size() >= kMostRunningJobs) {
        return 0;
    }
    const std::uint64_t id = ++d.nextId;
    if (!d.channel->toHost().write(detail::Kind::JobStart, id, payload.bytes())) {
        return 0;
    }
    d.jobs.emplace(id, std::move(events));
    detail::signalWakeEvent(d.channel->toHostEvent());
    return id;
}

void HostedModule::cancelJob(std::uint64_t job)
{
    Impl& d = *m_impl;
    const std::scoped_lock lock(d.mutex);
    if (d.jobs.contains(job) && d.channel && d.channel->toHost().write(detail::Kind::JobCancel, job, {})) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

void HostedModule::setSettings(std::string_view json)
{
    if (json.size() > kMostSettingsBytes) {
        return;
    }
    Impl& d = *m_impl;
    detail::WireWriter payload;
    payload.text(json);
    const std::scoped_lock lock(d.mutex);
    d.options.settings = std::string(json);
    if (d.channel && d.channel->toHost().write(detail::Kind::Settings, 0, payload.bytes())) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

CallResult HostedModule::listDevices(std::size_t provider)
{
    Impl& d = *m_impl;
    if (provider >= d.info.providers.size()) {
        return {CallStatus::Unavailable, {}, "the DLL has no such device provider"};
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(provider));
    return d.ask(detail::Kind::DeviceList, payload, "the device provider");
}

CallResult HostedModule::actOnDevice(std::size_t provider, std::string_view device, std::string_view action)
{
    Impl& d = *m_impl;
    if (provider >= d.info.providers.size() || !d.info.providers[provider].acts) {
        return {CallStatus::Unavailable, {}, "the device provider has no actions"};
    }
    if (device.empty() || device.size() > kMostDeviceBytes || action.empty() || action.size() > kMostActionBytes) {
        return {CallStatus::BadArgument, {}, "the device or the action is empty or too long"};
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(provider));
    payload.text(device);
    payload.text(action);
    return d.ask(detail::Kind::DeviceAct, payload, "the device provider");
}

bool HostedModule::claimWanted(std::string_view resource, std::string_view by)
{
    if (!validResource(resource) || by.size() > kMostClaimerBytes || !validUtf8(by)) {
        return false;
    }
    detail::WireWriter payload;
    payload.text(resource);
    payload.text(by);
    return m_impl->ask(detail::Kind::ClaimWanted, payload, "the extension", kClaimWantedWait).ok();
}

std::uint64_t HostedModule::openTap(std::size_t tap, const TapOpen& info, TapEvents events)
{
    Impl& d = *m_impl;
    if (tap >= d.info.frameTaps.size() || info.device.size() > kMostDeviceBytes) {
        if (events.failed) {
            events.failed("the extension has no such frame tap");
        }
        return 0;
    }
    std::shared_ptr<detail::TapSection> section = detail::TapSection::create(info.width, info.height);
    if (section == nullptr) {
        if (events.failed) {
            events.failed("the frame tap's shared picture cannot be made");
        }
        return 0;
    }
    std::string why;
    std::uint64_t id = 0;
    {
        const std::scoped_lock lock(d.mutex);
        if (d.state == Impl::State::Stopped) {
            if (events.failed) {
                events.failed("the extension is not running");
            }
            return 0;
        }
        id = d.nextTap + 1;
        Impl::TapRemote remote;
        remote.index = static_cast<std::uint32_t>(tap);
        remote.info = info;
        remote.section = std::move(section);
        why = d.openTapRemote(id, remote);
        if (why.empty()) {
            ++d.nextTap;
            remote.events = std::move(events);
            d.taps.emplace(id, std::move(remote));
            return id;
        }
    }
    if (events.failed) {
        events.failed(why);
    }
    return 0;
}

bool HostedModule::offerFrame(std::uint64_t tap, const TapFrame& frame)
{
    Impl& d = *m_impl;
    if (!validTapFrame(frame)) {
        return false;
    }
    std::shared_ptr<detail::TapSection> section;
    std::function<void(std::string)> failed;
    std::string why;
    {
        const std::scoped_lock lock(d.mutex);
        const auto found = d.taps.find(tap);
        if (found == d.taps.end() || found->second.failed) {
            return false;
        }
        if (d.state != Impl::State::Ready || !d.channel) {
            return true;
        }
        Impl::TapRemote& remote = found->second;
        if (!remote.opened || remote.generation != d.generation) {
            why = d.openTapRemote(tap, remote);
            if (!why.empty()) {
                remote.failed = true;
                failed = remote.events.failed;
            }
        }
        section = remote.section;
    }
    if (!why.empty()) {
        if (failed) {
            failed(why);
        }
        return false;
    }
    if (!section->put(frame)) {
        return false;
    }
    const std::scoped_lock lock(d.mutex);
    if (d.channel && d.taps.contains(tap) && d.channel->toHost().write(detail::Kind::TapFrame, tap, {})) {
        detail::signalWakeEvent(d.channel->toHostEvent());
        return true;
    }
    return false;
}

void HostedModule::closeTap(std::uint64_t tap)
{
    Impl& d = *m_impl;
    const std::scoped_lock lock(d.mutex);
    const auto found = d.taps.find(tap);
    if (found == d.taps.end()) {
        return;
    }
    const bool live = found->second.opened && found->second.generation == d.generation &&
                      d.state == Impl::State::Ready && d.channel;
    if (live && d.channel->toHost().write(detail::Kind::TapClose, tap, {})) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
    d.taps.erase(found);
}

int HostedModule::crashes() const
{
    const std::scoped_lock lock(m_impl->mutex);
    return m_impl->crashCount;
}

bool HostedModule::waitReady(std::optional<std::chrono::milliseconds> limit) const
{
    std::unique_lock lock(m_impl->mutex);
    const auto announcedReady = [this] {
        return m_impl->state == Impl::State::Ready && m_impl->announced == m_impl->generation;
    };
    m_impl->changed.wait_for(lock, limit.value_or(m_impl->options.startLimit),
                             [this, &announcedReady] { return announcedReady() || m_impl->state == Impl::State::Stopped; });
    return announcedReady();
}

bool HostedModule::ready() const
{
    const std::scoped_lock lock(m_impl->mutex);
    return m_impl->state == Impl::State::Ready;
}

bool HostedModule::hears(std::string_view topic) const
{
    const std::scoped_lock lock(m_impl->mutex);
    return m_impl->heard.contains(topic);
}

void HostedModule::appEvent(std::string_view topic, std::string_view json)
{
    if (topic.size() > kMostTopicBytes || json.size() > kMostEventBytes) {
        return;
    }
    Impl& d = *m_impl;
    detail::WireWriter payload;
    payload.text(topic);
    payload.text(json);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.heard.contains(topic)) {
        return;
    }
    if (d.channel->toHost().write(detail::Kind::AppEvent, 0, payload.bytes())) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

CallResult HostedModule::discover(std::size_t transport)
{
    Impl& d = *m_impl;
    if (transport >= d.info.transports.size()) {
        return {CallStatus::Unavailable, {}, "the DLL has no such transport"};
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(transport));
    return d.ask(detail::Kind::TransportDiscover, payload, "the transport");
}

bool HostedModule::openStream(std::size_t transport, std::uint64_t stream, const StreamRequest& request,
                              StreamEvents events)
{
    Impl& d = *m_impl;
    if (transport >= d.info.transports.size() || stream == 0 || request.phone.empty() ||
        request.phone.size() > kMostDeviceBytes || request.channel.empty() || request.channel.size() > kMostNameBytes ||
        request.session.size() > kMostSessionBytes) {
        return false;
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(transport));
    payload.text(request.phone);
    payload.text(request.channel);
    payload.text(request.session);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || d.streams.contains(stream) ||
        !d.channel->toHost().write(detail::Kind::StreamOpen, stream, payload.bytes())) {
        return false;
    }
    d.streams.emplace(stream, Impl::Stream{.events = std::make_shared<const StreamEvents>(std::move(events))});
    detail::signalWakeEvent(d.channel->toHostEvent());
    return true;
}

StreamSent HostedModule::sendStream(std::uint64_t stream, std::string_view bytes)
{
    Impl& d = *m_impl;
    if (bytes.size() > kMostStreamBytes) {
        return StreamSent::Failed;
    }
    const std::scoped_lock lock(d.mutex);
    const auto found = d.streams.find(stream);
    if (found == d.streams.end() || d.state != Impl::State::Ready || !d.channel) {
        return StreamSent::Failed;
    }
    if (bytes.empty()) {
        return StreamSent::Taken;
    }
    if (found->second.unsent + bytes.size() > kStreamWindow) {
        found->second.waiting = true;
        return StreamSent::Busy;
    }
    if (!d.channel->toHost().write(detail::Kind::StreamSend, stream, bytes)) {
        return StreamSent::Failed;
    }
    found->second.unsent += bytes.size();
    detail::signalWakeEvent(d.channel->toHostEvent());
    return StreamSent::Taken;
}

void HostedModule::closeStream(std::uint64_t stream)
{
    Impl& d = *m_impl;
    const std::scoped_lock lock(d.mutex);
    if (d.streams.erase(stream) > 0 && d.channel && d.channel->toHost().write(detail::Kind::StreamClose, stream, {})) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

CallResult HostedModule::listSources(MediaKind kind, std::size_t source)
{
    Impl& d = *m_impl;
    const std::size_t count = kind == MediaKind::Video ? d.info.videoSources.size() : d.info.audioSources.size();
    if (source >= count) {
        return {CallStatus::Unavailable, {}, "the DLL has no such source"};
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(kind));
    payload.u32(static_cast<std::uint32_t>(source));
    return d.ask(detail::Kind::SourceList, payload, "the source");
}

std::shared_ptr<MediaStream> HostedModule::openSource(MediaKind kind, std::size_t source, std::string_view id,
                                                      std::string_view params)
{
    Impl& d = *m_impl;
    const std::size_t count = kind == MediaKind::Video ? d.info.videoSources.size() : d.info.audioSources.size();
    if (source >= count || !validSourceId(id) || params.size() > kMostParamBytes) {
        return nullptr;
    }
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.process.valid() || d.sources.size() >= kMostStreams) {
        return nullptr;
    }
    const std::uint64_t stream = ++d.nextId;
    auto box = std::make_shared<detail::StreamBox>(stream, detail::kInvalidHandle, detail::StreamBox::Hooks{});
    detail::WireWriter checkPayload;
    checkPayload.u32(static_cast<std::uint32_t>(kind));
    checkPayload.u32(static_cast<std::uint32_t>(source));
    checkPayload.text(id);
    checkPayload.text(params.empty() ? std::string_view("{}") : params);
    checkPayload.u64(0);
    if (!detail::validHandle(box->wakeHandle()) || !d.channel->toHost().hasRoomFor(checkPayload.bytes())) {
        return nullptr;
    }
    std::uint64_t remote = 0;
    if (!d.channel->sendHandle(d.process.peerHandle(), box->wakeHandle(), false, remote)) {
        return nullptr;
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(kind));
    payload.u32(static_cast<std::uint32_t>(source));
    payload.text(id);
    payload.text(params.empty() ? std::string_view("{}") : params);
    payload.u64(remote);
    if (!d.channel->toHost().write(detail::Kind::SourceOpen, stream, payload.bytes())) {
        d.channel->discardSentHandle(d.process.peerHandle(), remote);
        return nullptr;
    }
    d.sources.emplace(stream, box);
    detail::signalWakeEvent(d.channel->toHostEvent());
    return box;
}

void HostedModule::closeSource(std::uint64_t stream)
{
    Impl& d = *m_impl;
    std::shared_ptr<detail::StreamBox> box;
    {
        const std::scoped_lock lock(d.mutex);
        const auto found = d.sources.find(stream);
        if (found == d.sources.end()) {
            return;
        }
        box = std::move(found->second);
        d.sources.erase(found);
        if (d.channel && d.channel->toHost().write(detail::Kind::SourceClose, stream, {})) {
            detail::signalWakeEvent(d.channel->toHostEvent());
        }
    }
    box->close();
}

std::shared_ptr<SinkPort> HostedModule::openSink(std::size_t sink, const SinkStart& start)
{
    Impl& d = *m_impl;
    if (sink >= d.info.sinks.size() || start.device.size() > kMostDeviceBytes || start.name.size() > kMostDeviceBytes) {
        return nullptr;
    }
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || !d.process.valid() || d.sinks.size() >= kMostSinks) {
        return nullptr;
    }
    const std::uint64_t id = ++d.nextId;
    std::shared_ptr<detail::SinkBox> box = detail::SinkBox::make(id, start);
    if (box == nullptr) {
        return nullptr;
    }
    detail::WireWriter checkPayload;
    checkPayload.u32(static_cast<std::uint32_t>(sink));
    checkPayload.text(start.device);
    checkPayload.text(start.name);
    checkPayload.u32(start.width);
    checkPayload.u32(start.height);
    checkPayload.u32(start.fps);
    checkPayload.u32(start.audio ? 1U : 0U);
    checkPayload.u64(0);
    checkPayload.u64(0);
    checkPayload.u64(0);
    if (!d.channel->toHost().hasRoomFor(checkPayload.bytes())) {
        return nullptr;
    }
    const std::array<detail::IpcHandle, 3> local{box->framesHandle(), box->soundsHandle(), box->wakeHandle()};
    std::array<std::uint64_t, 3> remote{};
    bool shared = true;
    for (std::size_t index = 0; index < local.size(); ++index) {
        if (detail::validHandle(local[index]) && shared) {
            shared = d.channel->sendHandle(d.process.peerHandle(), local[index], false, remote[index]);
        }
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(sink));
    payload.text(start.device);
    payload.text(start.name);
    payload.u32(start.width);
    payload.u32(start.height);
    payload.u32(start.fps);
    payload.u32(start.audio ? 1U : 0U);
    payload.u64(remote[0]);
    payload.u64(remote[1]);
    payload.u64(remote[2]);
    if (!shared || !d.channel->toHost().write(detail::Kind::SinkOpen, id, payload.bytes())) {
        for (const std::uint64_t token : remote) {
            d.channel->discardSentHandle(d.process.peerHandle(), token);
        }
        return nullptr;
    }
    d.sinks.emplace(id, box);
    detail::signalWakeEvent(d.channel->toHostEvent());
    return box;
}

void HostedModule::closeSink(std::uint64_t sink)
{
    Impl& d = *m_impl;
    std::shared_ptr<detail::SinkBox> box;
    {
        const std::scoped_lock lock(d.mutex);
        const auto found = d.sinks.find(sink);
        if (found == d.sinks.end()) {
            return;
        }
        box = std::move(found->second);
        d.sinks.erase(found);
        if (d.channel && d.channel->toHost().write(detail::Kind::SinkClose, sink, {})) {
            detail::signalWakeEvent(d.channel->toHostEvent());
        }
    }
    box->end("the sending stopped");
}

std::uint64_t HostedModule::startExport(std::size_t exporter, std::string_view input, std::string_view output,
                                        JobEvents events)
{
    Impl& d = *m_impl;
    if (exporter >= d.info.exporters.size() || input.empty() || output.empty() ||
        input.size() > kMostExportPathBytes || output.size() > kMostExportPathBytes) {
        return 0;
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(exporter));
    payload.text(input);
    payload.text(output);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel || d.jobs.size() >= kMostRunningJobs) {
        return 0;
    }
    const std::uint64_t id = ++d.nextId;
    if (!d.channel->toHost().write(detail::Kind::ExportStart, id, payload.bytes())) {
        return 0;
    }
    d.jobs.emplace(id, std::move(events));
    detail::signalWakeEvent(d.channel->toHostEvent());
    return id;
}

CallResult HostedModule::recognize(std::size_t engine, VisionKind kind, const VisionImage& image,
                                   std::string_view params)
{
    Impl& d = *m_impl;
    if (engine >= d.info.visionEngines.size()) {
        return {CallStatus::Unavailable, {}, "the DLL has no such vision engine"};
    }
    if ((d.info.visionEngines[engine].kinds & visionBit(kind)) == 0) {
        return {CallStatus::BadArgument, {},
                "the vision engine does not recognize " + std::string(visionKindName(kind))};
    }
    if (!validImage(image) || params.size() > kMostVisionParamBytes || !validUtf8(params)) {
        return {CallStatus::BadArgument, {}, "the picture or the params are not valid"};
    }
    const std::size_t row = std::size_t{4} * image.width;
    const std::uint64_t needed = std::uint64_t{row} * image.height;
    std::shared_ptr<detail::ImageSection> section;
    std::uint64_t id = 0;
    {
        const std::scoped_lock lock(d.mutex);
        if (d.state != Impl::State::Ready || !d.channel) {
            return {CallStatus::Unavailable, {},
                    d.state == Impl::State::Stopped ? "the extension stopped working and was turned off"
                                                    : "the extension is starting again"};
        }
        Impl::Sight& sight = d.sights[engine];
        if (sight.busy != 0) {
            return {CallStatus::TooSlow, {}, "the engine is still working on an earlier picture"};
        }
        if (sight.section == nullptr || sight.section->bytes() < needed) {
            sight.section = detail::ImageSection::create(needed);
            sight.sentTo.reset();
            if (sight.section == nullptr) {
                return {CallStatus::Failed, {}, "no shared memory could be made for the picture"};
            }
        }
        id = ++d.nextId;
        sight.busy = id;
        sight.sent = false;
        section = sight.section;
    }
    for (std::uint32_t line = 0; line < image.height; ++line) {
        std::memcpy(section->data() + std::size_t{line} * row, image.pixels.get() + std::size_t{line} * image.stride,
                    row);
    }
    std::unique_lock lock(d.mutex);
    Impl::Sight& sight = d.sights[engine];
    const auto failed = [&sight, id](CallStatus status, std::string problem) {
        if (sight.busy == id) {
            sight.busy = 0;
        }
        return CallResult{status, {}, std::move(problem)};
    };
    if (sight.busy != id) {
        return CallResult{CallStatus::TooSlow, {}, "the engine is still working on an earlier picture"};
    }
    if (d.state != Impl::State::Ready || !d.channel || !d.process.valid() || sight.section != section) {
        return failed(CallStatus::Unavailable, "the extension is starting again");
    }
    detail::WireWriter checkPayload;
    checkPayload.u32(static_cast<std::uint32_t>(engine));
    checkPayload.u32(static_cast<std::uint32_t>(kind));
    checkPayload.u32(image.width);
    checkPayload.u32(image.height);
    checkPayload.u64(0);
    checkPayload.u64(section->bytes());
    checkPayload.text(params.empty() ? std::string_view("{}") : params);
    if (!d.channel->toHost().hasRoomFor(checkPayload.bytes())) {
        return failed(CallStatus::Unavailable, "the extension's process is too busy to take the picture");
    }
    std::uint64_t copyToken = 0;
    if (sight.sentTo != d.launches &&
        !d.channel->sendHandle(d.process.peerHandle(), section->mapping(), true, copyToken)) {
        return failed(CallStatus::Failed, "the picture could not be handed to the extension's process");
    }
    detail::WireWriter payload;
    payload.u32(static_cast<std::uint32_t>(engine));
    payload.u32(static_cast<std::uint32_t>(kind));
    payload.u32(image.width);
    payload.u32(image.height);
    payload.u64(copyToken);
    payload.u64(section->bytes());
    payload.text(params.empty() ? std::string_view("{}") : params);
    if (!d.channel->toHost().write(detail::Kind::VisionRun, id, payload.bytes())) {
        if (copyToken != 0) {
            d.channel->discardSentHandle(d.process.peerHandle(), copyToken);
        }
        return failed(CallStatus::Unavailable, "the extension's process is too busy to take the picture");
    }
    if (copyToken != 0) {
        sight.sentTo = d.launches;
    }
    sight.sent = true;
    d.answers.emplace(id, std::nullopt);
    detail::signalWakeEvent(d.channel->toHostEvent());
    const std::chrono::milliseconds limit = d.options.visionLimit;
    const bool answered = d.changed.wait_for(lock, limit, [&d, id] { return d.answers.at(id).has_value(); });
    CallResult result = answered ? std::move(*d.answers.at(id))
                                 : CallResult{CallStatus::TooSlow, {},
                                              "the engine took longer than " + std::to_string(limit.count()) + " ms"};
    d.answers.erase(id);
    return result;
}

void HostedModule::deviceEvent(std::uint64_t device, std::string_view json)
{
    if (device == 0 || json.size() > kMostServiceBytes) {
        return;
    }
    Impl& d = *m_impl;
    detail::WireWriter payload;
    payload.text(json);
    const std::scoped_lock lock(d.mutex);
    if (d.state != Impl::State::Ready || !d.channel) {
        return;
    }
    if (d.channel->toHost().write(detail::Kind::DeviceEvent, device, payload.bytes())) {
        detail::signalWakeEvent(d.channel->toHostEvent());
    }
}

}
