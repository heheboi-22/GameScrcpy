#include "PresentClock.h"

#include <gs/base/Clock.h>

#include <QQuickWindow>

#include <utility>

namespace gs::render {

struct PresentClock::Native {};

PresentClock::PresentClock(QObject* parent) : QObject(parent), m_native(std::make_unique<Native>()) {}

PresentClock::~PresentClock()
{
    detach();
}

void PresentClock::setSink(Sink sink)
{
    m_sink = std::move(sink);
}

void PresentClock::setModeSink(ModeSink sink)
{
    m_modeSink = std::move(sink);
}

void PresentClock::setDiscardSink(DiscardSink sink)
{
    m_discardSink = std::move(sink);
}

void PresentClock::setLateSink(LateSink sink)
{
    m_lateSink = std::move(sink);
}

void PresentClock::detach()
{
    if (m_connection) {
        disconnect(m_connection);
        m_connection = {};
    }
    m_window = nullptr;
    m_pendingCount = 0;
    m_presented = false;
    m_drew = false;
    m_shownPresentCount = 0;
    m_shownPresentRefresh = 0;
}

bool PresentClock::attach(QQuickWindow* window)
{
    if (window == nullptr) {
        return false;
    }
    if (window != m_window) {
        detach();
        m_window = window;
        m_connection = connect(
            window, &QQuickWindow::afterFrameEnd, this, [this] { afterFrame(); }, Qt::DirectConnection);
    }
    return refreshSwapChain();
}

bool PresentClock::refreshSwapChain()
{
    return m_window != nullptr;
}

void PresentClock::drew(std::int64_t ptsUs, std::int64_t receivedUs, std::int64_t takenUs)
{
    m_drew = true;
    m_drawn = {ptsUs, receivedUs, takenUs, 0};
}

void PresentClock::afterFrame()
{
    if (!m_drew || m_window == nullptr) {
        m_drew = false;
        return;
    }
    m_drew = false;
    m_presented = true;
    ++m_lastPresentCount;

    if (m_mode != PresentationMode::Composed) {
        m_mode = PresentationMode::Composed;
        if (m_modeSink) {
            m_modeSink(m_mode);
        }
    }

    Sample shown = m_drawn;
    shown.screenUs = SteadyClock{}.now().count();
    if (m_sink) {
        m_sink(shown, m_mode);
    }
}

}
