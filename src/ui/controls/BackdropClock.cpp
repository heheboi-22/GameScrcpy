// Shared backdrop animation clock and window occlusion tracker.
#include "BackdropClock.h"

#include "BackdropClockPlatform.h"

#include <QtCore/QMetaObject>
#include <QtCore/QRandomGenerator>

#include <algorithm>

BackdropClock::BackdropClock(QObject* parent) : QObject(parent)
{
    m_clock.start();
    const std::optional<quint32> chosen = seedFrom(qgetenv("GS_BACKDROP_SEED"));
    m_seed = chosen.has_value() ? *chosen : QRandomGenerator::global()->generate();
    m_fixedTime = timeFrom(qgetenv("GS_BACKDROP_TIME"));
    gs::ui::controls::registerBackdropClock(this, m_hooks);
}

BackdropClock::~BackdropClock()
{
    gs::ui::controls::unregisterBackdropClock(this, m_hooks);
}

std::optional<quint32> BackdropClock::seedFrom(const QByteArray& text)
{
    bool ok = false;
    const qulonglong value = text.trimmed().toULongLong(&ok);
    if (!ok || value > 0xFFFFFFFFull) {
        return std::nullopt;
    }
    return static_cast<quint32>(value);
}

std::optional<double> BackdropClock::timeFrom(const QByteArray& text)
{
    bool ok = false;
    const double value = text.trimmed().toDouble(&ok);
    if (!ok || !qIsFinite(value) || value < 0) {
        return std::nullopt;
    }
    return value;
}

double BackdropClock::now() const
{
    if (m_fixedTime.has_value()) {
        return *m_fixedTime;
    }
    return static_cast<double>(m_clock.nsecsElapsed()) / 1e9;
}

bool BackdropClock::covered(QWindow* window)
{
    if (window == nullptr) {
        return false;
    }
    const auto found = std::find_if(m_watched.begin(), m_watched.end(),
                                    [window](const Watched& kept) { return kept.window == window; });
    if (found != m_watched.end()) {
        return found->covered;
    }
    m_watched.push_back({window, coveredNow(window)});
    connect(window, &QWindow::visibilityChanged, this, &BackdropClock::windowsMoved);
    connect(window, &QObject::destroyed, this, [this] {
        std::erase_if(m_watched, [](const Watched& kept) { return kept.window.isNull(); });
    });
    return m_watched.back().covered;
}

void BackdropClock::windowsMoved()
{
    if (m_recheckQueued || m_watched.empty()) {
        return;
    }
    m_recheckQueued = true;
    QMetaObject::invokeMethod(this, &BackdropClock::recheck, Qt::QueuedConnection);
}

void BackdropClock::recheck()
{
    m_recheckQueued = false;
    bool moved = false;
    for (Watched& kept : m_watched) {
        if (kept.window.isNull()) {
            continue;
        }
        const bool now = coveredNow(kept.window);
        moved = moved || now != kept.covered;
        kept.covered = now;
    }
    if (moved) {
        ++m_revision;
        emit coverChanged();
    }
}

bool BackdropClock::coveredNow(const QWindow* window)
{
    return gs::ui::controls::isWindowCoveredPlatform(window);
}
