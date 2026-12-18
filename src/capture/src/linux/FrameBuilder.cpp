// Linux capture frame builder and BGRA/YUY2/MJPEG-to-NV12 conversion.
#include "gs/capture/FrameBuilder.h"

#include <gs/media/FrameUploader.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

namespace gs::capture {

namespace {

int evenUp(int value) noexcept
{
    return (value + 1) & ~1;
}

}

void bgraToNv12(const std::uint8_t* pixels, std::ptrdiff_t pitch, int width, int height, std::uint8_t* luma,
                std::ptrdiff_t lumaPitch, std::uint8_t* chroma, std::ptrdiff_t chromaPitch) noexcept
{
    for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = pixels + y * pitch;
        std::uint8_t* out = luma + y * lumaPitch;
        for (int x = 0; x < width; ++x) {
            const int blue = row[4 * x];
            const int green = row[4 * x + 1];
            const int red = row[4 * x + 2];
            out[x] = static_cast<std::uint8_t>(((47 * red + 157 * green + 16 * blue + 128) >> 8) + 16);
        }
    }
    for (int y = 0; y < (height + 1) / 2; ++y) {
        const std::uint8_t* top = pixels + (2 * y) * pitch;
        const std::uint8_t* bottom = pixels + std::min(2 * y + 1, height - 1) * pitch;
        std::uint8_t* out = chroma + y * chromaPitch;
        for (int x = 0; x < (width + 1) / 2; ++x) {
            int blue = 0;
            int green = 0;
            int red = 0;
            for (const std::uint8_t* row : {top, bottom}) {
                for (const int column : {2 * x, std::min(2 * x + 1, width - 1)}) {
                    blue += row[4 * column];
                    green += row[4 * column + 1];
                    red += row[4 * column + 2];
                }
            }
            blue = (blue + 2) / 4;
            green = (green + 2) / 4;
            red = (red + 2) / 4;
            out[2 * x] = static_cast<std::uint8_t>(((-26 * red - 86 * green + 112 * blue + 128) >> 8) + 128);
            out[2 * x + 1] = static_cast<std::uint8_t>(((112 * red - 102 * green - 10 * blue + 128) >> 8) + 128);
        }
    }
}

struct FrameBuilder::State {
    State(media::NativeGpuDevice device, Deliver deliverFn)
        : uploader(device), deliver(std::move(deliverFn))
    {
    }

    ~State()
    {
        closeMjpeg();
    }

    void closeMjpeg() noexcept
    {
        if (sws != nullptr) {
            sws_freeContext(sws);
            sws = nullptr;
        }
        if (mjpegFrame != nullptr) {
            av_frame_free(&mjpegFrame);
        }
        if (mjpegPacket != nullptr) {
            av_packet_free(&mjpegPacket);
        }
        if (mjpegCodec != nullptr) {
            avcodec_free_context(&mjpegCodec);
        }
    }

    bool ensureMjpeg() noexcept
    {
        if (mjpegCodec != nullptr) {
            return true;
        }
        const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_MJPEG);
        if (codec == nullptr) {
            return false;
        }
        mjpegCodec = avcodec_alloc_context3(codec);
        if (mjpegCodec == nullptr) {
            return false;
        }
        if (avcodec_open2(mjpegCodec, codec, nullptr) < 0) {
            closeMjpeg();
            return false;
        }
        mjpegFrame = av_frame_alloc();
        mjpegPacket = av_packet_alloc();
        if (mjpegFrame == nullptr || mjpegPacket == nullptr) {
            closeMjpeg();
            return false;
        }
        return true;
    }

    media::VideoFrame decodeMjpeg(const CaptureSample& sample, const media::FrameStamp& stamp)
    {
        if (sample.bytes.empty() || !ensureMjpeg()) {
            return {};
        }
        av_packet_unref(mjpegPacket);
        mjpegPacket->data = const_cast<std::uint8_t*>(sample.bytes.data());
        mjpegPacket->size = static_cast<int>(sample.bytes.size());
        if (avcodec_send_packet(mjpegCodec, mjpegPacket) < 0) {
            return {};
        }
        av_frame_unref(mjpegFrame);
        if (avcodec_receive_frame(mjpegCodec, mjpegFrame) < 0) {
            return {};
        }
        const int width = mjpegFrame->width > 0 ? mjpegFrame->width : sample.width;
        const int height = mjpegFrame->height > 0 ? mjpegFrame->height : sample.height;
        if (width <= 0 || height <= 0) {
            return {};
        }
        const int lumaPitch = evenUp(width);
        const int rows = evenUp(height);
        scratch.resize(static_cast<std::size_t>(lumaPitch) * static_cast<std::size_t>(rows) * 3 / 2);
        std::uint8_t* luma = scratch.data();
        std::uint8_t* chroma = luma + static_cast<std::ptrdiff_t>(lumaPitch) * rows;

        AVPixelFormat srcFormat = static_cast<AVPixelFormat>(mjpegFrame->format);
        switch (srcFormat) {
        case AV_PIX_FMT_YUVJ420P:
            srcFormat = AV_PIX_FMT_YUV420P;
            break;
        case AV_PIX_FMT_YUVJ422P:
            srcFormat = AV_PIX_FMT_YUV422P;
            break;
        case AV_PIX_FMT_YUVJ444P:
            srcFormat = AV_PIX_FMT_YUV444P;
            break;
        case AV_PIX_FMT_YUVJ440P:
            srcFormat = AV_PIX_FMT_YUV440P;
            break;
        default:
            break;
        }
        sws = sws_getCachedContext(sws, width, height, srcFormat, width, height, AV_PIX_FMT_NV12, SWS_BILINEAR, nullptr,
                                   nullptr, nullptr);
        if (sws == nullptr) {
            return {};
        }
        std::uint8_t* dstData[4] = {luma, chroma, nullptr, nullptr};
        int dstLinesize[4] = {lumaPitch, lumaPitch, 0, 0};
        if (sws_scale(sws, mjpegFrame->data, mjpegFrame->linesize, 0, height, dstData, dstLinesize) <= 0) {
            return {};
        }
        return uploader.nv12({luma, lumaPitch, chroma, lumaPitch}, width, height, stamp);
    }

    media::FrameUploader uploader;
    Deliver deliver;
    std::vector<std::uint8_t> scratch;
    AVCodecContext* mjpegCodec = nullptr;
    AVFrame* mjpegFrame = nullptr;
    AVPacket* mjpegPacket = nullptr;
    SwsContext* sws = nullptr;
    mutable std::mutex mutex;
    std::string problem;
    CaptureProblem code = CaptureProblem::None;
    std::optional<std::chrono::steady_clock::time_point> problemSince;
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint16_t> session{1};
};

FrameBuilder::FrameBuilder(media::NativeGpuDevice device, Deliver deliver)
    : m_state(std::make_unique<State>(device, std::move(deliver)))
{
}

FrameBuilder::~FrameBuilder() = default;

void FrameBuilder::build(const CaptureSample& sample)
{
    if (sample.width <= 0 || sample.height <= 0) {
        m_state->dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const media::FrameStamp stamp{
        .ptsUs = sample.ptsUs,
        .session = m_state->session.load(std::memory_order_relaxed),
        .receivedUs = sample.receivedUs,
        .color = sample.color,
    };
    media::VideoFrame frame;
    switch (sample.kind) {
    case SampleKind::Nv12: {
        const std::ptrdiff_t pitch = sample.pitch > 0 ? sample.pitch : sample.width;
        const std::ptrdiff_t chromaOffset =
            sample.chromaOffset > 0 ? sample.chromaOffset : pitch * static_cast<std::ptrdiff_t>(sample.height);
        const std::size_t needed =
            static_cast<std::size_t>(chromaOffset) +
            static_cast<std::size_t>(pitch) * static_cast<std::size_t>((sample.height + 1) / 2);
        if (sample.bytes.size() >= needed) {
            frame = m_state->uploader.nv12(
                {sample.bytes.data(), pitch, sample.bytes.data() + chromaOffset, pitch},
                sample.width, sample.height, stamp);
        }
        break;
    }
    case SampleKind::Yuy2: {
        const std::ptrdiff_t pitch = sample.pitch > 0 ? sample.pitch : static_cast<std::ptrdiff_t>(sample.width) * 2;
        if (sample.bytes.size() >= static_cast<std::size_t>(pitch) * static_cast<std::size_t>(sample.height)) {
            frame = m_state->uploader.yuy2(sample.bytes.data(), pitch, sample.width, sample.height, stamp);
        }
        break;
    }
    case SampleKind::Bgra: {
        const std::ptrdiff_t pitch = sample.pitch > 0 ? sample.pitch : static_cast<std::ptrdiff_t>(sample.width) * 4;
        if (sample.bytes.size() >= static_cast<std::size_t>(pitch) * static_cast<std::size_t>(sample.height)) {
            const int lumaPitch = evenUp(sample.width);
            const int rows = evenUp(sample.height);
            m_state->scratch.resize(static_cast<std::size_t>(lumaPitch) * static_cast<std::size_t>(rows) * 3 / 2);
            std::uint8_t* luma = m_state->scratch.data();
            std::uint8_t* chroma = luma + static_cast<std::ptrdiff_t>(lumaPitch) * rows;
            bgraToNv12(sample.bytes.data(), pitch, sample.width, sample.height, luma, lumaPitch, chroma, lumaPitch);
            frame = m_state->uploader.nv12({luma, lumaPitch, chroma, lumaPitch}, sample.width, sample.height, stamp);
        }
        break;
    }
    case SampleKind::Mjpg:
        frame = m_state->decodeMjpeg(sample, stamp);
        break;
    case SampleKind::H264:
    case SampleKind::Texture:
        break;
    }
    if (!frame) {
        m_state->dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (m_state->deliver) {
        m_state->deliver(std::move(frame));
    }
}

void FrameBuilder::reset()
{
    m_state->session.fetch_add(1, std::memory_order_relaxed);
    m_state->closeMjpeg();
    const std::scoped_lock lock(m_state->mutex);
    m_state->problem.clear();
    m_state->code = CaptureProblem::None;
    m_state->problemSince.reset();
}

std::string FrameBuilder::problem() const
{
    const std::scoped_lock lock(m_state->mutex);
    return m_state->problem;
}

CaptureProblem FrameBuilder::problemCode() const
{
    const std::scoped_lock lock(m_state->mutex);
    return m_state->code;
}

std::optional<std::chrono::steady_clock::time_point> FrameBuilder::problemSince() const
{
    const std::scoped_lock lock(m_state->mutex);
    return m_state->problemSince;
}

std::uint64_t FrameBuilder::dropped() const noexcept
{
    return m_state->dropped.load(std::memory_order_relaxed) + m_state->uploader.dropped();
}

std::uint16_t FrameBuilder::session() const noexcept
{
    return m_state->session.load(std::memory_order_relaxed);
}

}
