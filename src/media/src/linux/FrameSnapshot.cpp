#include "gs/media/FrameSnapshot.h"

#include "../PlaneReader.h"
#include "gs/media/VideoDecoder.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <map>
#include <mutex>
#include <utility>

namespace gs::media {

namespace {

constexpr unsigned kWantLuma = 1U;
constexpr unsigned kWantColor = 2U;

struct Region {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
};

struct FrameDeleter {
    void operator()(AVFrame* frame) const noexcept { av_frame_free(&frame); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

std::shared_ptr<LumaSnapshot> blankFor(const LumaSnapshot& meta, bool color)
{
    auto snapshot = std::make_shared<LumaSnapshot>(meta);
    snapshot->luma.resize(static_cast<std::size_t>(meta.width) * static_cast<std::size_t>(meta.height));
    if (color) {
        snapshot->chroma.resize(std::size_t{2} * static_cast<std::size_t>(meta.chromaWidth()) *
                                static_cast<std::size_t>(meta.chromaHeight()));
    }
    return snapshot;
}

void copyRows(std::uint8_t* to, const std::uint8_t* from, std::ptrdiff_t pitch, int width, int height)
{
    for (int y = 0; y < height; ++y) {
        std::memcpy(to + static_cast<std::ptrdiff_t>(y) * width, from + static_cast<std::ptrdiff_t>(y) * pitch,
                    static_cast<std::size_t>(width));
    }
}

void interleave(std::uint8_t* to, const AVFrame& frame, int width, int height, int left, int top)
{
    for (int y = 0; y < height; ++y) {
        std::uint8_t* row = to + static_cast<std::ptrdiff_t>(y) * 2 * width;
        const std::uint8_t* cb =
            frame.data[1] + static_cast<std::ptrdiff_t>(y + top / 2) * frame.linesize[1] + left / 2;
        const std::uint8_t* cr =
            frame.data[2] + static_cast<std::ptrdiff_t>(y + top / 2) * frame.linesize[2] + left / 2;
        for (int x = 0; x < width; ++x) {
            row[2 * x] = cb[x];
            row[2 * x + 1] = cr[x];
        }
    }
}

bool inMemory(int format) noexcept
{
    return format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P || format == AV_PIX_FMT_NV12;
}

void copyMemory(LumaSnapshot& made, const AVFrame& frame, int left, int top)
{
    copyRows(made.luma.data(), frame.data[0] + static_cast<std::ptrdiff_t>(top) * frame.linesize[0] + left,
             frame.linesize[0], made.width, made.height);
    if (!made.colored()) {
        return;
    }
    if (frame.format == AV_PIX_FMT_NV12) {
        copyRows(made.chroma.data(), frame.data[1] + static_cast<std::ptrdiff_t>(top / 2) * frame.linesize[1] + left,
                 frame.linesize[1], 2 * made.chromaWidth(), made.chromaHeight());
    } else {
        interleave(made.chroma.data(), frame, made.chromaWidth(), made.chromaHeight(), left, top);
    }
}

void copyPlanes(LumaSnapshot& made, const Planes& planes, int left, int top)
{
    if (made.luma.size() < static_cast<std::size_t>(made.width) * static_cast<std::size_t>(made.height)) {
        return;
    }
    copyRows(made.luma.data(), planes.luma + planes.lumaPitch * static_cast<std::ptrdiff_t>(top) + left,
             planes.lumaPitch, made.width, made.height);
    if (!made.colored()) {
        return;
    }
    const auto chromaLeft = static_cast<std::ptrdiff_t>(left) / 2 * planes.chromaStep;
    const auto chromaTop = static_cast<std::ptrdiff_t>(top) / 2;
    const std::uint8_t* cb = planes.cb + planes.chromaPitch * chromaTop + chromaLeft;
    const std::uint8_t* cr = planes.cr + planes.chromaPitch * chromaTop + chromaLeft;
    const int width = made.chromaWidth();
    const int height = made.chromaHeight();
    for (int y = 0; y < height; ++y) {
        std::uint8_t* row = made.chroma.data() + static_cast<std::ptrdiff_t>(y) * 2 * width;
        const std::uint8_t* fromCb = cb + planes.chromaPitch * static_cast<std::ptrdiff_t>(y);
        const std::uint8_t* fromCr = cr + planes.chromaPitch * static_cast<std::ptrdiff_t>(y);
        for (int x = 0; x < width; ++x) {
            row[2 * x] = fromCb[static_cast<std::ptrdiff_t>(x) * planes.chromaStep];
            row[2 * x + 1] = fromCr[static_cast<std::ptrdiff_t>(x) * planes.chromaStep];
        }
    }
}

}

struct FrameSnapshots::State {
    State() : last(av_frame_alloc()), reader(nullptr) {}

    std::atomic<unsigned> wanted{0};
    std::atomic<std::uint64_t> offered{0};
    mutable std::mutex mutex;
    std::uint64_t sequence = 0;
    std::map<std::uint64_t, Listener> listeners;
    std::uint64_t lastListener = 0;
    std::shared_ptr<const LumaSnapshot> latest;
    SnapshotCounters counters;
    std::mutex lastMutex;
    FramePtr last;
    LumaSnapshot lastMeta;
    int lastLeft = 0;
    int lastTop = 0;
    std::mutex readerMutex;
    PlaneReader reader;
    std::mutex cropMutex;
    std::array<double, 4> crop{0.0, 0.0, 1.0, 1.0};
    bool cropped = false;
    std::mutex watchMutex;
    std::map<std::uint64_t, Watcher> watchers;
    std::uint64_t lastWatcher = 0;

    void tell()
    {
        const std::scoped_lock lock(watchMutex);
        for (const auto& [id, watcher] : watchers) {
            watcher();
        }
    }

    void count(std::uint64_t SnapshotCounters::* field)
    {
        const std::scoped_lock lock(mutex);
        ++(counters.*field);
    }

    std::uint64_t nextSequence()
    {
        const std::scoped_lock lock(mutex);
        return ++sequence;
    }

    Region regionOf(int width, int height)
    {
        std::array<double, 4> box{};
        bool on = false;
        {
            const std::scoped_lock lock(cropMutex);
            box = crop;
            on = cropped;
        }
        if (!on || width < 2 || height < 2) {
            return {0, 0, width, height};
        }
        const auto even = [](int value) { return value & ~1; };
        const int left = std::clamp(even(static_cast<int>(std::floor(box[0] * width + 1e-6))), 0, even(width) - 2);
        const int top = std::clamp(even(static_cast<int>(std::floor(box[1] * height + 1e-6))), 0, even(height) - 2);
        const int right = std::clamp(even(static_cast<int>(std::ceil((box[0] + box[2]) * width - 1e-6)) + 1), left + 2,
                                     even(width));
        const int bottom = std::clamp(even(static_cast<int>(std::ceil((box[1] + box[3]) * height - 1e-6)) + 1), top + 2,
                                      even(height));
        return {left, top, right - left, bottom - top};
    }

    void keep(const AVFrame& frame, const LumaSnapshot& meta, const Region& region)
    {
        const std::scoped_lock lock(lastMutex);
        if (last == nullptr) {
            return;
        }
        av_frame_unref(last.get());
        lastMeta = {};
        lastLeft = 0;
        lastTop = 0;
        if (frame.buf[0] != nullptr && av_frame_ref(last.get(), &frame) >= 0) {
            lastMeta = meta;
            lastLeft = region.left;
            lastTop = region.top;
        }
    }

    void publish(std::shared_ptr<LumaSnapshot> made)
    {
        std::shared_ptr<const LumaSnapshot> shared = std::move(made);
        std::map<std::uint64_t, Listener> notify;
        {
            const std::scoped_lock lock(mutex);
            latest = shared;
            ++counters.made;
            notify = listeners;
        }
        for (const auto& entry : notify) {
            entry.second(shared);
        }
    }

    std::shared_ptr<LumaSnapshot> extract(const AVFrame& frame, const LumaSnapshot& meta, bool color, int left, int top)
    {
        auto candidate = blankFor(meta, color);
        if (inMemory(frame.format)) {
            copyMemory(*candidate, frame, left, top);
            return candidate;
        }
        const std::scoped_lock lock(readerMutex);
        const bool ok = reader.read(frame, [&](const Planes& planes) { copyPlanes(*candidate, planes, left, top); });
        return ok ? candidate : nullptr;
    }

    struct Shot {
        std::uint64_t frame = 0;
        std::int64_t ptsUs = 0;
        std::uint16_t session = 0;
        bool overrideStamp = false;
    };

    std::shared_ptr<LumaSnapshot> shoot(const Shot& stamp, bool color)
    {
        const FramePtr held(av_frame_alloc());
        if (held == nullptr) {
            return nullptr;
        }
        LumaSnapshot meta;
        int left = 0;
        int top = 0;
        {
            const std::scoped_lock lock(lastMutex);
            if (last == nullptr || last->buf[0] == nullptr || av_frame_ref(held.get(), last.get()) < 0) {
                return nullptr;
            }
            meta = lastMeta;
            left = lastLeft;
            top = lastTop;
        }
        if (stamp.overrideStamp) {
            meta.frame = stamp.frame;
            meta.ptsUs = stamp.ptsUs;
            meta.session = stamp.session;
        }
        if (meta.width <= 0 || meta.height <= 0) {
            return nullptr;
        }
        if (color) {
            meta.matrix = yuvToRgb(*held);
        }
        std::shared_ptr<LumaSnapshot> shot = extract(*held, meta, color, left, top);
        if (shot == nullptr) {
            count(&SnapshotCounters::failed);
            return nullptr;
        }
        shot->sequence = nextSequence();
        return shot;
    }
};

FrameSnapshots::FrameSnapshots(NativeGpuDevice, int) : m_state(std::make_unique<State>()) {}

FrameSnapshots::~FrameSnapshots() = default;

std::uint64_t FrameSnapshots::subscribe(Listener listener)
{
    const std::scoped_lock lock(m_state->mutex);
    const std::uint64_t id = ++m_state->lastListener;
    m_state->listeners.emplace(id, std::move(listener));
    return id;
}

void FrameSnapshots::unsubscribe(std::uint64_t listener)
{
    const std::scoped_lock lock(m_state->mutex);
    m_state->listeners.erase(listener);
}

void FrameSnapshots::setCrop(double x, double y, double width, double height)
{
    const std::scoped_lock lock(m_state->cropMutex);
    m_state->crop = {x, y, width, height};
    m_state->cropped = width > 0.0 && height > 0.0 && (x > 0.0 || y > 0.0 || x + width < 1.0 || y + height < 1.0);
}

void FrameSnapshots::clearCrop()
{
    const std::scoped_lock lock(m_state->cropMutex);
    m_state->crop = {0.0, 0.0, 1.0, 1.0};
    m_state->cropped = false;
}

void FrameSnapshots::request(bool color) noexcept
{
    m_state->wanted.fetch_or(color ? kWantLuma | kWantColor : kWantLuma, std::memory_order_acq_rel);
}

void FrameSnapshots::offer(const VideoFrame& frame)
{
    if (!frame) {
        return;
    }
    offer(*frame.avFrame(), frame.ptsUs(), frame.session());
}

void FrameSnapshots::offer(const AVFrame& frame, std::int64_t ptsUs, std::uint16_t session)
{
    State& state = *m_state;
    LumaSnapshot meta;
    meta.frame = state.offered.fetch_add(1, std::memory_order_acq_rel) + 1;
    meta.ptsUs = ptsUs;
    meta.session = session;
    const Region region = state.regionOf(frame.width, frame.height);
    meta.width = region.width;
    meta.height = region.height;
    state.keep(frame, meta, region);
    state.tell();
    if (state.wanted.load(std::memory_order_acquire) == 0) {
        return;
    }
    const unsigned wanted = state.wanted.exchange(0, std::memory_order_acq_rel);
    if (wanted == 0) {
        return;
    }
    const bool color = (wanted & kWantColor) != 0;
    if (frame.width <= 0 || frame.height <= 0) {
        state.count(&SnapshotCounters::failed);
        return;
    }
    if (color) {
        meta.matrix = yuvToRgb(frame);
    }
    auto made = state.extract(frame, meta, color, region.left, region.top);
    if (made == nullptr) {
        state.count(&SnapshotCounters::failed);
        return;
    }
    made->sequence = state.nextSequence();
    state.publish(std::move(made));
}

void FrameSnapshots::poll() {}

void FrameSnapshots::finish() {}

void FrameSnapshots::forget()
{
    {
        const std::scoped_lock lock(m_state->lastMutex);
        if (m_state->last != nullptr) {
            av_frame_unref(m_state->last.get());
        }
        m_state->lastMeta = {};
    }
    const std::scoped_lock lock(m_state->mutex);
    m_state->latest.reset();
}

std::shared_ptr<const LumaSnapshot> FrameSnapshots::capture(bool color)
{
    State& state = *m_state;
    std::shared_ptr<LumaSnapshot> made = state.shoot({}, color);
    if (made == nullptr) {
        return nullptr;
    }
    std::shared_ptr<const LumaSnapshot> shared = std::move(made);
    const std::scoped_lock lock(state.mutex);
    state.latest = shared;
    ++state.counters.made;
    ++state.counters.captured;
    return shared;
}

void FrameSnapshots::offerUnchanged(std::int64_t ptsUs, std::uint16_t session)
{
    State& state = *m_state;
    const std::uint64_t frame = state.offered.fetch_add(1, std::memory_order_acq_rel) + 1;
    state.tell();
    if (state.wanted.load(std::memory_order_acquire) == 0) {
        return;
    }
    const unsigned wanted = state.wanted.exchange(0, std::memory_order_acq_rel);
    std::shared_ptr<LumaSnapshot> made =
        state.shoot({.frame = frame, .ptsUs = ptsUs, .session = session, .overrideStamp = true},
                    (wanted & kWantColor) != 0);
    if (made == nullptr) {
        state.wanted.fetch_or(wanted, std::memory_order_acq_rel);
        return;
    }
    state.publish(std::move(made));
}

std::uint64_t FrameSnapshots::offered() const noexcept
{
    return m_state->offered.load(std::memory_order_acquire);
}

std::shared_ptr<const LumaSnapshot> FrameSnapshots::latest() const
{
    const std::scoped_lock lock(m_state->mutex);
    return m_state->latest;
}

SnapshotCounters FrameSnapshots::counters() const
{
    const std::scoped_lock lock(m_state->mutex);
    return m_state->counters;
}

std::uint64_t FrameSnapshots::watch(Watcher watcher)
{
    const std::scoped_lock lock(m_state->watchMutex);
    const std::uint64_t id = ++m_state->lastWatcher;
    m_state->watchers.emplace(id, std::move(watcher));
    return id;
}

void FrameSnapshots::unwatch(std::uint64_t watcher)
{
    const std::scoped_lock lock(m_state->watchMutex);
    m_state->watchers.erase(watcher);
}

std::vector<std::uint8_t> rgbOf(const LumaSnapshot& shot, int left, int top, int width, int height)
{
    const std::size_t chromaRow = std::size_t{2} * static_cast<std::size_t>(shot.chromaWidth());
    if (!shot.colored() || width <= 0 || height <= 0 || left < 0 || top < 0 || left > shot.width - width ||
        top > shot.height - height ||
        shot.luma.size() < static_cast<std::size_t>(shot.width) * static_cast<std::size_t>(shot.height) ||
        shot.chroma.size() < chromaRow * static_cast<std::size_t>(shot.chromaHeight())) {
        return {};
    }
    const auto& rows = shot.matrix.rows;
    std::vector<std::uint8_t> rgb(std::size_t{3} * static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* luma =
            shot.luma.data() + static_cast<std::size_t>(top + y) * static_cast<std::size_t>(shot.width);
        const std::uint8_t* chroma = shot.chroma.data() + static_cast<std::size_t>((top + y) / 2) * chromaRow;
        std::uint8_t* out =
            rgb.data() + std::size_t{3} * static_cast<std::size_t>(y) * static_cast<std::size_t>(width);
        for (int x = 0; x < width; ++x) {
            const int column = left + x;
            const auto light = static_cast<float>(luma[column]);
            const auto blue = static_cast<float>(chroma[2 * (column / 2)]);
            const auto red = static_cast<float>(chroma[2 * (column / 2) + 1]);
            for (std::size_t channel = 0; channel < rows.size(); ++channel) {
                const auto& row = rows[channel];
                const float value = row[0] * light + row[1] * blue + row[2] * red + row[3] * 255.0F;
                out[3 * x + static_cast<int>(channel)] =
                    static_cast<std::uint8_t>(std::clamp(value, 0.0F, 255.0F) + 0.5F);
            }
        }
    }
    return rgb;
}

}
