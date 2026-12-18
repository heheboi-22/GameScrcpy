#include "../HwDecoderBackend.h"

#include <d3d11_4.h>
#include <wrl/client.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

#include <cstdint>
#include <utility>

namespace gs::media::detail {

namespace {

using Microsoft::WRL::ComPtr;

constexpr int kSurfacesHeldAfterDecoding = 5;

bool useSampleableSurfaces(AVCodecContext* context)
{
    AVBufferRef* frames = nullptr;
    if (avcodec_get_hw_frames_parameters(context, context->hw_device_ctx, AV_PIX_FMT_D3D11, &frames) < 0) {
        return false;
    }
    auto* framesContext = reinterpret_cast<AVHWFramesContext*>(frames->data);
    static_cast<AVD3D11VAFramesContext*>(framesContext->hwctx)->BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    framesContext->initial_pool_size += kSurfacesHeldAfterDecoding;
    if (av_hwframe_ctx_init(frames) < 0) {
        av_buffer_unref(&frames);
        return false;
    }
    av_buffer_unref(&context->hw_frames_ctx);
    context->hw_frames_ctx = frames;
    return true;
}

void releaseOwner(void* opaque, std::uint8_t*)
{
    delete static_cast<std::shared_ptr<void>*>(opaque);
}

void applyColor(AVFrame& frame, VideoColor color) noexcept
{
    switch (color.matrix) {
    case VideoMatrix::Bt601:
        frame.colorspace = AVCOL_SPC_SMPTE170M;
        break;
    case VideoMatrix::Bt709:
        frame.colorspace = AVCOL_SPC_BT709;
        break;
    case VideoMatrix::Automatic:
        frame.colorspace = AVCOL_SPC_UNSPECIFIED;
        break;
    }
    frame.color_range = color.fullRange ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
}

}

AVBufferRef* createHardwareDeviceContext(NativeGpuDevice device)
{
    auto* d3dDevice = static_cast<ID3D11Device*>(device);
    if (d3dDevice == nullptr) {
        return nullptr;
    }
    ComPtr<ID3D11DeviceContext> immediate;
    d3dDevice->GetImmediateContext(&immediate);
    if (ComPtr<ID3D11Multithread> multithread; SUCCEEDED(immediate.As(&multithread))) {
        multithread->SetMultithreadProtected(TRUE);
    }
    AVBufferRef* context = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (context == nullptr) {
        return nullptr;
    }
    auto* hardwareContext = reinterpret_cast<AVHWDeviceContext*>(context->data);
    d3dDevice->AddRef();
    static_cast<AVD3D11VADeviceContext*>(hardwareContext->hwctx)->device = d3dDevice;
    if (av_hwdevice_ctx_init(context) < 0) {
        av_buffer_unref(&context);
    }
    return context;
}

AVPixelFormat chooseHardwareFormat(AVCodecContext* context, const AVPixelFormat* formats)
{
    for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        if (*format == AV_PIX_FMT_D3D11 && useSampleableSurfaces(context)) {
            return AV_PIX_FMT_D3D11;
        }
    }
    return avcodec_default_get_format(context, formats);
}

bool isHardwarePixelFormat(int format) noexcept
{
    return format == AV_PIX_FMT_D3D11;
}

VideoFrame wrapHardwareTexture(NativeGpuTexture texture, unsigned slice, int width, int height,
                               std::shared_ptr<void> owner, std::int64_t ptsUs, std::uint16_t session,
                               std::int64_t receivedUs, VideoColor color)
{
    auto* d3dTexture = static_cast<ID3D11Texture2D*>(texture);
    if (d3dTexture == nullptr || width <= 0 || height <= 0) {
        return {};
    }
    AVFrame* frame = av_frame_alloc();
    if (frame == nullptr) {
        return {};
    }
    auto* holder = new std::shared_ptr<void>(std::move(owner));
    frame->buf[0] = av_buffer_create(reinterpret_cast<std::uint8_t*>(d3dTexture), sizeof(d3dTexture), releaseOwner,
                                     holder, AV_BUFFER_FLAG_READONLY);
    if (frame->buf[0] == nullptr) {
        delete holder;
        av_frame_free(&frame);
        return {};
    }
    frame->format = AV_PIX_FMT_D3D11;
    frame->width = width;
    frame->height = height;
    frame->data[0] = reinterpret_cast<std::uint8_t*>(d3dTexture);
    frame->data[1] = reinterpret_cast<std::uint8_t*>(static_cast<std::intptr_t>(slice));
    frame->pts = ptsUs;
    applyColor(*frame, color);
    return VideoFrame::adopt(frame, session, receivedUs);
}

}
