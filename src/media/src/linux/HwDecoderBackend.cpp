#include "../HwDecoderBackend.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

namespace gs::media::detail {

AVBufferRef* createHardwareDeviceContext(NativeGpuDevice device)
{
    if (device == nullptr) {
        return nullptr;
    }
    AVBufferRef* context = nullptr;
    if (av_hwdevice_ctx_create(&context, AV_HWDEVICE_TYPE_VAAPI, nullptr, nullptr, 0) < 0) {
        return nullptr;
    }
    return context;
}

AVPixelFormat chooseHardwareFormat(AVCodecContext* context, const AVPixelFormat* formats)
{
    for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        if (*format == AV_PIX_FMT_VAAPI) {
            return AV_PIX_FMT_VAAPI;
        }
    }
    return avcodec_default_get_format(context, formats);
}

bool isHardwarePixelFormat(int format) noexcept
{
    return format == AV_PIX_FMT_VAAPI || format == AV_PIX_FMT_DRM_PRIME;
}

VideoFrame wrapHardwareTexture(NativeGpuTexture, unsigned, int, int, std::shared_ptr<void>, std::int64_t,
                               std::uint16_t, std::int64_t, VideoColor)
{
    return {};
}

}
