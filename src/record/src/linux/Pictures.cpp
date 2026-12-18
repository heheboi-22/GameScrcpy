#include "Pictures.h"

#include <gs/vision/Matcher.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <optional>
#include <system_error>

namespace gs::record {

namespace {

constexpr int kBytesPerPixel = 4;

bool hasAlphaChannel(AVPixelFormat format) noexcept
{
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
    return desc != nullptr && (desc->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
}

}

struct PictureReader::State {
};

PictureReader::PictureReader() : m_state(std::make_unique<State>()) {}
PictureReader::~PictureReader() = default;

PictureProblem PictureReader::read(const std::filesystem::path& file, Picture& picture)
{
    picture = {};
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) {
        return PictureProblem::Missing;
    }

    const std::string pathStr = file.string();
    AVFormatContext* formatCtx = nullptr;
    if (avformat_open_input(&formatCtx, pathStr.c_str(), nullptr, nullptr) < 0 || formatCtx == nullptr) {
        return PictureProblem::Unreadable;
    }
    struct FormatGuard {
        AVFormatContext* ctx;
        ~FormatGuard() { avformat_close_input(&ctx); }
    } formatGuard{formatCtx};

    if (avformat_find_stream_info(formatCtx, nullptr) < 0) {
        return PictureProblem::Unreadable;
    }

    const int streamIdx = av_find_best_stream(formatCtx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (streamIdx < 0) {
        return PictureProblem::Unreadable;
    }

    const AVCodecParameters* params = formatCtx->streams[streamIdx]->codecpar;
    const AVCodec* codec = avcodec_find_decoder(params->codec_id);
    if (codec == nullptr) {
        return PictureProblem::Unreadable;
    }

    AVCodecContext* codecCtx = avcodec_alloc_context3(codec);
    if (codecCtx == nullptr) {
        return PictureProblem::Unreadable;
    }
    struct CodecGuard {
        AVCodecContext* ctx;
        ~CodecGuard() { avcodec_free_context(&ctx); }
    } codecGuard{codecCtx};

    if (avcodec_parameters_to_context(codecCtx, params) < 0 || avcodec_open2(codecCtx, codec, nullptr) < 0) {
        return PictureProblem::Unreadable;
    }

    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    struct FrameGuard {
        AVPacket* p;
        AVFrame* f;
        ~FrameGuard()
        {
            av_packet_free(&p);
            av_frame_free(&f);
        }
    } frameGuard{packet, frame};

    if (packet == nullptr || frame == nullptr) {
        return PictureProblem::Unreadable;
    }

    bool decoded = false;
    while (av_read_frame(formatCtx, packet) >= 0) {
        if (packet->stream_index == streamIdx) {
            if (avcodec_send_packet(codecCtx, packet) >= 0) {
                if (avcodec_receive_frame(codecCtx, frame) >= 0) {
                    decoded = true;
                    av_packet_unref(packet);
                    break;
                }
            }
        }
        av_packet_unref(packet);
    }
    if (!decoded) {
        avcodec_send_packet(codecCtx, nullptr);
        if (avcodec_receive_frame(codecCtx, frame) >= 0) {
            decoded = true;
        }
    }
    if (!decoded || frame->width <= 0 || frame->height <= 0) {
        return PictureProblem::Unreadable;
    }

    if (frame->width > vision::kMaxTemplateSide || frame->height > vision::kMaxTemplateSide
        || static_cast<std::int64_t>(frame->width) * frame->height > vision::kMaxTemplatePixels) {
        return PictureProblem::TooLarge;
    }

    const auto srcFmt = static_cast<AVPixelFormat>(frame->format);
    SwsContext* sws = sws_getContext(frame->width, frame->height, srcFmt, frame->width, frame->height,
                                     AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (sws == nullptr) {
        return PictureProblem::Unreadable;
    }

    picture.rgba.resize(static_cast<std::size_t>(frame->width) * static_cast<std::size_t>(frame->height) * kBytesPerPixel);
    std::uint8_t* dstData[4] = {picture.rgba.data(), nullptr, nullptr, nullptr};
    int dstLinesize[4] = {frame->width * kBytesPerPixel, 0, 0, 0};
    sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dstData, dstLinesize);
    sws_freeContext(sws);

    picture.width = frame->width;
    picture.height = frame->height;
    picture.alpha = hasAlphaChannel(srcFmt);
    return PictureProblem::None;
}

std::optional<Picture> PictureReader::scaled(const Picture& picture, int width, int height)
{
    if (picture.empty() || width <= 0 || height <= 0) {
        return std::nullopt;
    }
    if (width == picture.width && height == picture.height) {
        return picture;
    }

    SwsContext* sws = sws_getContext(picture.width, picture.height, AV_PIX_FMT_RGBA, width, height, AV_PIX_FMT_RGBA,
                                     SWS_AREA, nullptr, nullptr, nullptr);
    if (sws == nullptr) {
        return std::nullopt;
    }

    Picture result{.width = width, .height = height, .alpha = picture.alpha};
    result.rgba.resize(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * kBytesPerPixel);

    const std::uint8_t* srcData[4] = {picture.rgba.data(), nullptr, nullptr, nullptr};
    int srcLinesize[4] = {picture.width * kBytesPerPixel, 0, 0, 0};
    std::uint8_t* dstData[4] = {result.rgba.data(), nullptr, nullptr, nullptr};
    int dstLinesize[4] = {width * kBytesPerPixel, 0, 0, 0};
    sws_scale(sws, srcData, srcLinesize, 0, picture.height, dstData, dstLinesize);
    sws_freeContext(sws);

    return result;
}

}
