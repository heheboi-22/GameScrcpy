#include "VideoRenderNode.h"

#include "VideoGeometry.h"

#include <gs/base/Log.h>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <QImage>
#include <QQuickWindow>
#include <QRunnable>
#include <QSGSimpleTextureNode>
#include <QSGTexture>
#include <QThread>

#include <algorithm>
#include <cstring>
#include <utility>

namespace gs::render {

namespace {

class RepaintJob final : public QRunnable
{
public:
    RepaintJob(QQuickWindow* window, std::shared_ptr<WakeFlag> wake) : m_window(window), m_wake(std::move(wake)) {}

    void run() override
    {
        m_wake->posted.store(false, std::memory_order_release);
        if (m_window != nullptr) {
            m_window->update();
        }
    }

private:
    QQuickWindow* m_window;
    std::shared_ptr<WakeFlag> m_wake;
};

QSGTexture* makePlaceholderTexture(QQuickWindow* window)
{
    if (window == nullptr) {
        return nullptr;
    }
    QImage empty(1, 1, QImage::Format_RGBA8888);
    empty.fill(Qt::transparent);
    return window->createTextureFromImage(empty);
}

}

struct VideoRenderNode::Backend {
    SwsContext* sws = nullptr;
    AVFrame* transferred = nullptr;
    QImage rgba;
    QSGSimpleTextureNode* textureNode = nullptr;
    bool hasRealFrame = false;
    std::vector<VideoFilter> wantedFilters;
    std::vector<FilterStatus> filterStatus;
    bool filterStatusChanged = false;

    ~Backend()
    {
        if (sws != nullptr) {
            sws_freeContext(sws);
        }
        if (transferred != nullptr) {
            av_frame_free(&transferred);
        }
    }
};

VideoRenderNode::VideoRenderNode(QQuickWindow* window)
    : m_window(window), m_wake(std::make_shared<WakeFlag>()), m_backend(std::make_unique<Backend>())
{
    setFlag(QSGNode::UsePreprocess, true);
    m_guiWake = qEnvironmentVariable("GS_RENDER_WAKE") == u"gui" ||
                (m_window != nullptr && QThread::currentThread() == m_window->thread());
    m_present.setSink([this](const PresentClock::Sample& sample, PresentationMode) {
        if (m_slot) {
            m_slot->recordScreen(sample.ptsUs, sample.receivedUs, sample.takenUs, sample.screenUs);
        }
    });
    m_present.setModeSink([this](PresentationMode mode) {
        if (m_slot) {
            m_slot->setPresentationMode(mode);
        }
    });
    m_present.setDiscardSink([this](std::uint32_t frames) {
        if (m_slot) {
            m_slot->recordDiscarded(frames);
        }
    });
    m_present.setLateSink([this](std::uint32_t samples) {
        if (m_slot) {
            m_slot->recordLatePresentation(samples);
        }
    });
    if (m_window != nullptr) {
        m_present.attach(m_window);
        if (QSGTexture* placeholder = makePlaceholderTexture(m_window); placeholder != nullptr) {
            m_backend->textureNode = new QSGSimpleTextureNode();
            m_backend->textureNode->setOwnsTexture(true);
            m_backend->textureNode->setFiltering(QSGTexture::Linear);
            m_backend->textureNode->setTexture(placeholder);
            m_backend->textureNode->setRect(QRectF());
            appendChildNode(m_backend->textureNode);
        }
    }
}

VideoRenderNode::~VideoRenderNode()
{
    if (m_slot) {
        m_slot->clearRenderWaker(m_wakeOwner);
    }
    m_present.detach();
    releaseResources();
}

void VideoRenderNode::setSource(std::shared_ptr<FrameSlot> slot, bool frozen, const void* owner)
{
    if (slot != m_slot || owner != m_wakeOwner) {
        if (m_slot) {
            m_slot->clearRenderWaker(m_wakeOwner);
        }
        m_slot = std::move(slot);
        m_wakeOwner = owner;
        m_pipelineTried = false;
        m_pipelineProblem.clear();
        m_reportedProblem.clear();
        installWake();
    }
    m_frozen = frozen;
}

void VideoRenderNode::installWake()
{
    if (!m_slot || m_window == nullptr || m_guiWake || m_wakeOwner == nullptr) {
        return;
    }
    m_slot->setRenderWaker(m_wakeOwner, [this] { postWake(); });
}

void VideoRenderNode::postWake()
{
    QQuickWindow* window = m_window;
    if (window == nullptr || !window->isExposed()) {
        return;
    }
    if (m_wake->posted.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    window->scheduleRenderJob(new RepaintJob(window, m_wake), QQuickWindow::NoStage);
}

void VideoRenderNode::takeFrame()
{
    if (!m_slot) {
        return;
    }
    std::int64_t takenUs = 0;
    media::VideoFrame frame = m_slot->take(&takenUs);
    if (frame && !m_frozen) {
        const QSize size(frame.width(), frame.height());
        m_takenPtsUs = frame.ptsUs();
        m_takenReceivedUs = frame.receivedUs();
        m_takenUs = takenUs;
        m_frame = std::move(frame);
        m_frameChanged = true;
        m_drewFrame = true;
        if (size != m_reportedSize) {
            m_reportedSize = size;
            m_slot->wakeGui();
        }
    }
    if (m_slot->pending()) {
        if (m_guiWake || m_window == nullptr) {
            m_slot->wakeGui();
        } else {
            m_window->update();
        }
    }
}

void VideoRenderNode::setBounds(const QRectF& bounds)
{
    m_bounds = bounds;
}

void VideoRenderNode::setCrop(const QRectF& crop)
{
    m_crop = crop;
}

void VideoRenderNode::setCard(const QRectF& card, float radius)
{
    m_card = card;
    m_cardRadius = radius;
}

void VideoRenderNode::setSharpness(float sharpness)
{
    m_sharpness = sharpness;
}

void VideoRenderNode::setFilters(std::vector<VideoFilter> filters)
{
    if (!m_backend) {
        return;
    }
    if (filters == m_backend->wantedFilters) {
        return;
    }
    m_backend->wantedFilters = std::move(filters);
    m_backend->filterStatus.clear();
    for (const VideoFilter& filter : m_backend->wantedFilters) {
        FilterStatus status;
        status.id = filter.id;
        status.error = "Custom HLSL video filters are not yet supported on Linux";
        m_backend->filterStatus.push_back(std::move(status));
    }
    m_backend->filterStatusChanged = true;
}

bool VideoRenderNode::takeFilterStatus(std::vector<FilterStatus>& status)
{
    if (!m_backend || !m_backend->filterStatusChanged) {
        return false;
    }
    status = m_backend->filterStatus;
    m_backend->filterStatusChanged = false;
    return true;
}

QSize VideoRenderNode::frameSize() const
{
    return m_frame ? QSize(m_frame.width(), m_frame.height()) : QSize();
}

void VideoRenderNode::preprocess()
{
    m_wake->posted.store(false, std::memory_order_release);
    m_drewFrame = false;
    takeFrame();
    m_ready = false;

    if (!m_backend || m_backend->textureNode == nullptr) {
        return;
    }

    if (m_backend->textureNode->texture() == nullptr && m_window != nullptr) {
        if (QSGTexture* placeholder = makePlaceholderTexture(m_window); placeholder != nullptr) {
            m_backend->textureNode->setTexture(placeholder);
        }
        m_backend->hasRealFrame = false;
    }

    if (!m_frame || m_window == nullptr || m_bounds.isEmpty()) {
        if (!m_backend->textureNode->rect().isEmpty()) {
            m_backend->textureNode->setRect(QRectF());
        }
        return;
    }

    const QSize size(m_frame.width(), m_frame.height());
    m_drawnRect = fitted(croppedSize(size, m_crop), m_bounds);
    if (m_drawnRect.isEmpty()) {
        if (!m_backend->textureNode->rect().isEmpty()) {
            m_backend->textureNode->setRect(QRectF());
        }
        return;
    }

    if (m_frameChanged || !m_backend->hasRealFrame) {
        const AVFrame* source = m_frame.avFrame();
        if (source == nullptr || source->width <= 0 || source->height <= 0) {
            reportProblem("empty video frame");
            return;
        }
        if (source->format == AV_PIX_FMT_VAAPI || source->format == AV_PIX_FMT_DRM_PRIME) {
            if (m_backend->transferred == nullptr) {
                m_backend->transferred = av_frame_alloc();
            } else {
                av_frame_unref(m_backend->transferred);
            }
            if (m_backend->transferred == nullptr || av_hwframe_transfer_data(m_backend->transferred, source, 0) < 0) {
                reportProblem("failed to transfer hardware video frame");
                return;
            }
            source = m_backend->transferred;
        }

        const int w = source->width;
        const int h = source->height;
        m_backend->sws = sws_getCachedContext(
            m_backend->sws, w, h, static_cast<AVPixelFormat>(source->format), w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR,
            nullptr, nullptr, nullptr);
        if (m_backend->sws == nullptr) {
            reportProblem("failed to create color converter");
            return;
        }

        if (m_backend->rgba.width() != w || m_backend->rgba.height() != h) {
            m_backend->rgba = QImage(w, h, QImage::Format_RGBA8888);
        }
        std::uint8_t* dstData[4] = {m_backend->rgba.bits(), nullptr, nullptr, nullptr};
        int dstStride[4] = {static_cast<int>(m_backend->rgba.bytesPerLine()), 0, 0, 0};
        sws_scale(m_backend->sws, source->data, source->linesize, 0, h, dstData, dstStride);

        QSGTexture* texture = m_window->createTextureFromImage(m_backend->rgba);
        if (texture == nullptr) {
            reportProblem("failed to upload video texture");
            return;
        }

        m_backend->textureNode->setTexture(texture);
        m_backend->hasRealFrame = true;
        m_frameChanged = false;
        clearProblem();
    }

    if (m_backend->hasRealFrame) {
        const qreal fw = static_cast<qreal>(m_frame.width());
        const qreal fh = static_cast<qreal>(m_frame.height());
        const QRectF srcRect(m_crop.x() * fw, m_crop.y() * fh, m_crop.width() * fw, m_crop.height() * fh);
        if (m_backend->textureNode->sourceRect() != srcRect) {
            m_backend->textureNode->setSourceRect(srcRect);
        }
        if (m_backend->textureNode->rect() != m_drawnRect) {
            m_backend->textureNode->setRect(m_drawnRect);
        }
        m_ready = true;
    }

    if (m_ready && m_drewFrame) {
        m_present.drew(m_takenPtsUs, m_takenReceivedUs, m_takenUs);
    }
}

void VideoRenderNode::prepare()
{
    // Frame upload and child QSGSimpleTextureNode updates happen in preprocess(),
    // before QSGBatchRenderer builds render passes.
}

void VideoRenderNode::render(const RenderState*)
{
    // Rendered by Qt Quick's QRhi-backed child QSGSimpleTextureNode.
}

void VideoRenderNode::releaseResources()
{
    m_ready = false;
    if (m_backend) {
        if (m_backend->sws != nullptr) {
            sws_freeContext(m_backend->sws);
            m_backend->sws = nullptr;
        }
        if (m_backend->transferred != nullptr) {
            av_frame_free(&m_backend->transferred);
        }
        m_backend->rgba = QImage();
        m_backend->hasRealFrame = false;
        m_frameChanged = static_cast<bool>(m_frame);
        if (m_backend->textureNode != nullptr) {
            m_backend->textureNode->setRect(QRectF());
        }
    }
}

QSGRenderNode::StateFlags VideoRenderNode::changedStates() const
{
    return {};
}

QSGRenderNode::RenderingFlags VideoRenderNode::flags() const
{
    return BoundedRectRendering | DepthAwareRendering;
}

QRectF VideoRenderNode::rect() const
{
    return m_drawnRect;
}

void VideoRenderNode::reportProblem(const char* text)
{
    if (text == nullptr || m_reportedProblem == text) {
        return;
    }
    m_reportedProblem = text;
    if (m_slot) {
        m_slot->wakeGui();
    }
}

void VideoRenderNode::clearProblem()
{
    if (m_reportedProblem.empty()) {
        return;
    }
    m_reportedProblem.clear();
    if (m_slot) {
        m_slot->wakeGui();
    }
}

}
