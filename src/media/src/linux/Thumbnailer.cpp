#include "gs/media/Thumbnailer.h"

#include "../PlaneReader.h"
#include "gs/media/ColorMatrix.h"
#include "gs/media/VideoDecoder.h"

extern "C" {
#include <libavutil/frame.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace gs::media {

namespace {

Thumbnail scaleDown(const Planes& planes, int width, int height, const ColorMatrix& matrix, int longSide)
{
    const double factor = static_cast<double>(longSide) / std::max(width, height);
    const int outWidth = std::max(1, static_cast<int>(std::lround(width * factor)));
    const int outHeight = std::max(1, static_cast<int>(std::lround(height * factor)));
    Thumbnail thumbnail{outWidth, outHeight,
                        std::vector<std::uint32_t>(static_cast<std::size_t>(outWidth) * outHeight)};
    constexpr int kSamples = 2;
    for (int y = 0; y < outHeight; ++y) {
        for (int x = 0; x < outWidth; ++x) {
            std::array<float, 3> rgb{};
            for (int sy = 0; sy < kSamples; ++sy) {
                for (int sx = 0; sx < kSamples; ++sx) {
                    const int px =
                        std::min(width - 1, static_cast<int>((x + (sx + 0.5) / kSamples) * width / outWidth));
                    const int py =
                        std::min(height - 1, static_cast<int>((y + (sy + 0.5) / kSamples) * height / outHeight));
                    const float luma = planes.luma[py * planes.lumaPitch + px] / 255.0f;
                    const std::ptrdiff_t chroma = (py / 2) * planes.chromaPitch + (px / 2) * planes.chromaStep;
                    const float cb = planes.cb[chroma] / 255.0f;
                    const float cr = planes.cr[chroma] / 255.0f;
                    for (std::size_t c = 0; c < rgb.size(); ++c) {
                        const auto& row = matrix.rows[c];
                        rgb[c] += row[0] * luma + row[1] * cb + row[2] * cr + row[3];
                    }
                }
            }
            std::uint32_t pixel = 0xff000000U;
            for (std::size_t c = 0; c < rgb.size(); ++c) {
                const float mean = rgb[c] / (kSamples * kSamples);
                const auto value = static_cast<std::uint32_t>(std::clamp(std::lround(mean * 255.0f), 0L, 255L));
                pixel |= value << (16 - 8 * c);
            }
            thumbnail.pixels[static_cast<std::size_t>(y) * outWidth + x] = pixel;
        }
    }
    return thumbnail;
}

}

struct Thumbnailer::State {
    explicit State(NativeGpuDevice device) : reader(device) {}

    PlaneReader reader;
    std::optional<Thumbnail> ready;
};

Thumbnailer::Thumbnailer(NativeGpuDevice device) : m_state(std::make_unique<State>(device)) {}

Thumbnailer::~Thumbnailer() = default;

void Thumbnailer::request(const VideoFrame& frame, int longSide)
{
    if (!frame) {
        return;
    }
    m_state->ready = make(*frame.avFrame(), longSide);
}

std::optional<Thumbnail> Thumbnailer::collect()
{
    return std::exchange(m_state->ready, std::nullopt);
}

std::optional<Thumbnail> Thumbnailer::make(const VideoFrame& frame, int longSide)
{
    if (!frame) {
        return std::nullopt;
    }
    return make(*frame.avFrame(), longSide);
}

std::optional<Thumbnail> Thumbnailer::make(const AVFrame& frame, int longSide)
{
    if (frame.width <= 0 || frame.height <= 0 || longSide <= 0) {
        return std::nullopt;
    }
    const ColorMatrix matrix = yuvToRgb(frame);
    std::optional<Thumbnail> thumbnail;
    m_state->reader.read(frame, [&](const Planes& planes) {
        thumbnail = scaleDown(planes, frame.width, frame.height, matrix, longSide);
    });
    return thumbnail;
}

}
