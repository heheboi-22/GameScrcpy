#pragma once

#include "PresentClock.h"

#include <gs/media/VideoDecoder.h>
#include <gs/render/FrameSlot.h>
#include <gs/render/VideoFilter.h>

#include <QRectF>
#include <QSGRenderNode>
#include <QSize>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class QQuickWindow;

namespace gs::render {

struct WakeFlag {
    std::atomic<bool> posted{false};
};

class VideoRenderNode final : public QSGRenderNode
{
public:
    explicit VideoRenderNode(QQuickWindow* window);
    ~VideoRenderNode() override;

    void setSource(std::shared_ptr<FrameSlot> slot, bool frozen, const void* owner);
    void setBounds(const QRectF& bounds);
    void setCrop(const QRectF& crop);
    void setCard(const QRectF& card, float radius);
    void setSharpness(float sharpness);
    void setFilters(std::vector<VideoFilter> filters);
    bool takeFilterStatus(std::vector<FilterStatus>& status);
    [[nodiscard]] QSize frameSize() const;

    void preprocess() override;
    void prepare() override;
    void render(const RenderState* state) override;
    void releaseResources() override;
    [[nodiscard]] StateFlags changedStates() const override;
    [[nodiscard]] RenderingFlags flags() const override;
    [[nodiscard]] QRectF rect() const override;

    [[nodiscard]] const char* problem() const noexcept { return m_reportedProblem.c_str(); }

private:
    struct Backend;

    void takeFrame();
    void installWake();
    void postWake();
    void reportProblem(const char* text);
    void clearProblem();

    QQuickWindow* m_window = nullptr;
    std::shared_ptr<FrameSlot> m_slot;
    const void* m_wakeOwner = nullptr;
    std::shared_ptr<WakeFlag> m_wake;
    PresentClock m_present;
    bool m_guiWake = false;
    bool m_frozen = false;
    media::VideoFrame m_frame;
    bool m_frameChanged = false;
    bool m_ready = false;
    bool m_pipelineTried = false;
    std::string m_pipelineProblem;
    std::string m_reportedProblem;
    QSize m_reportedSize;
    QRectF m_bounds;
    QRectF m_drawnRect;
    QRectF m_crop{0.0, 0.0, 1.0, 1.0};
    QRectF m_card;
    float m_cardRadius = 0.0F;
    float m_sharpness = 0.0F;
    std::int64_t m_takenPtsUs = 0;
    std::int64_t m_takenReceivedUs = 0;
    std::int64_t m_takenUs = 0;
    bool m_drewFrame = false;
    std::unique_ptr<Backend> m_backend;
};

}
