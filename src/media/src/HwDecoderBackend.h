#pragma once

#include "gs/media/GpuHandle.h"
#include "gs/media/VideoDecoder.h"

extern "C" {
#include <libavutil/pixfmt.h>
}

#include <cstdint>
#include <memory>

struct AVBufferRef;
struct AVCodecContext;

namespace gs::media::detail {

[[nodiscard]] AVBufferRef* createHardwareDeviceContext(NativeGpuDevice device);
[[nodiscard]] AVPixelFormat chooseHardwareFormat(AVCodecContext* context, const AVPixelFormat* formats);
[[nodiscard]] bool isHardwarePixelFormat(int format) noexcept;
[[nodiscard]] VideoFrame wrapHardwareTexture(NativeGpuTexture texture, unsigned slice, int width, int height,
                                             std::shared_ptr<void> owner, std::int64_t ptsUs, std::uint16_t session,
                                             std::int64_t receivedUs, VideoColor color);

}
