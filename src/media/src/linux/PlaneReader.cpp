#include "../PlaneReader.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixfmt.h>
}

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gs::media {

struct PlaneReader::Impl {
    Impl() : transfer(av_frame_alloc()) {}
    ~Impl() { av_frame_free(&transfer); }

    bool read(const AVFrame& frame, const std::function<void(const Planes&)>& use)
    {
        if (frame.width <= 0 || frame.height <= 0) {
            return false;
        }
        switch (frame.format) {
        case AV_PIX_FMT_YUV420P:
        case AV_PIX_FMT_YUVJ420P:
            use({frame.data[0], frame.linesize[0], frame.data[1], frame.data[2], frame.linesize[1], 1});
            return true;
        case AV_PIX_FMT_NV12:
            use({frame.data[0], frame.linesize[0], frame.data[1], frame.data[1] + 1, frame.linesize[1], 2});
            return true;
        case AV_PIX_FMT_P010LE:
            use(narrowPlanes(reinterpret_cast<const std::uint16_t*>(frame.data[0]), frame.linesize[0],
                             reinterpret_cast<const std::uint16_t*>(frame.data[1]), frame.linesize[1], frame.width,
                             frame.height));
            return true;
        case AV_PIX_FMT_VAAPI:
        case AV_PIX_FMT_DRM_PRIME:
            return readHardware(frame, use);
        default:
            return false;
        }
    }

    bool readHardware(const AVFrame& frame, const std::function<void(const Planes&)>& use)
    {
        if (transfer == nullptr) {
            return false;
        }
        av_frame_unref(transfer);
        if (av_hwframe_transfer_data(transfer, &frame, 0) < 0) {
            return false;
        }
        transfer->width = frame.width;
        transfer->height = frame.height;
        const bool ok = read(*transfer, use);
        av_frame_unref(transfer);
        return ok;
    }

    Planes narrowPlanes(const std::uint16_t* luma, std::ptrdiff_t lumaPitch, const std::uint16_t* chroma,
                        std::ptrdiff_t chromaPitch, int width, int height)
    {
        const int chromaHeight = (height + 1) / 2;
        const auto lumaRow = static_cast<std::size_t>(width);
        const int chromaPairs = (width + 1) / 2;
        const auto chromaRow = static_cast<std::size_t>(2 * chromaPairs);
        wide.assign(lumaRow * static_cast<std::size_t>(height) + chromaRow * static_cast<std::size_t>(chromaHeight), 0);
        const auto lumaStep = lumaPitch / static_cast<std::ptrdiff_t>(sizeof(std::uint16_t));
        for (int y = 0; y < height; ++y) {
            const std::uint16_t* from = luma + lumaStep * static_cast<std::ptrdiff_t>(y);
            std::uint8_t* to = wide.data() + lumaRow * static_cast<std::size_t>(y);
            for (int x = 0; x < width; ++x) {
                to[x] = static_cast<std::uint8_t>(from[x] >> 8U);
            }
        }
        const auto chromaStep = chromaPitch / static_cast<std::ptrdiff_t>(sizeof(std::uint16_t));
        std::uint8_t* chromaOut = wide.data() + lumaRow * static_cast<std::size_t>(height);
        for (int y = 0; y < chromaHeight; ++y) {
            const std::uint16_t* from = chroma + chromaStep * static_cast<std::ptrdiff_t>(y);
            std::uint8_t* to = chromaOut + chromaRow * static_cast<std::size_t>(y);
            for (int x = 0; x < chromaPairs; ++x) {
                to[2 * x] = static_cast<std::uint8_t>(from[2 * x] >> 8U);
                to[2 * x + 1] = static_cast<std::uint8_t>(from[2 * x + 1] >> 8U);
            }
        }
        return {wide.data(), static_cast<std::ptrdiff_t>(lumaRow), chromaOut, chromaOut + 1,
                static_cast<std::ptrdiff_t>(chromaRow), 2};
    }

    AVFrame* transfer = nullptr;
    std::vector<std::uint8_t> wide;
};

PlaneReader::PlaneReader(NativeGpuDevice) : m_impl(std::make_unique<Impl>()) {}

PlaneReader::~PlaneReader() = default;

bool PlaneReader::read(const AVFrame& frame, const std::function<void(const Planes&)>& use)
{
    return m_impl->read(frame, use);
}

}
