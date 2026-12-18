#include "gs/render/GraphicsDevice.h"

#include <QQuickWindow>
#include <QtGlobal>

#include <memory>
#include <utility>

namespace gs::render {

void GraphicsDevice::configureQtGraphicsApi()
{
    if (!qEnvironmentVariableIsSet("QT_QPA_UPDATE_IDLE_TIME")) {
        qputenv("QT_QPA_UPDATE_IDLE_TIME", "0");
    }
}

std::unique_ptr<GraphicsDevice> GraphicsDevice::create(bool debugLayer, bool forceWarp)
{
    std::unique_ptr<GraphicsDevice> result(new GraphicsDevice);
    result->m_debugLayer = debugLayer;
    result->m_warp = forceWarp;
    result->m_description = forceWarp ? "Qt Quick RHI (software fallback)" : "Qt Quick RHI (Vulkan/OpenGL)";
    return result;
}

GraphicsDevice::~GraphicsDevice() = default;

std::vector<std::string> GraphicsDevice::debugErrors(std::size_t) const
{
    return {};
}

void GraphicsDevice::share(QQuickWindow& window) const
{
    struct Frame {
        bool open = false;
        bool held = false;
    };
    const auto frame = std::make_shared<Frame>();
    QObject::connect(
        &window, &QQuickWindow::beforeFrameBegin, &window, [frame] { frame->open = true; }, Qt::DirectConnection);
    QObject::connect(
        &window, &QQuickWindow::beforeRendering, &window,
        [this, frame] {
            if (frame->open && !frame->held) {
                m_rendering.lock();
                frame->held = true;
            }
        },
        Qt::DirectConnection);
    QObject::connect(
        &window, &QQuickWindow::afterFrameEnd, &window,
        [this, frame] {
            frame->open = false;
            if (std::exchange(frame->held, false)) {
                m_rendering.unlock();
            }
        },
        Qt::DirectConnection);
}

}
