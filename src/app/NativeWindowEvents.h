// Platform native window event helpers for GridWindow and MirrorWindow.
#pragma once

#include <QByteArray>
#include <QMargins>
#include <QRect>
#include <QSize>

#include <cstdint>

class QQuickWindow;

namespace gs::app {

enum class MirrorNativeEventKind : std::uint8_t {
    None,
    EnterSizeMove,
    ExitSizeMove,
    Sizing,
    RestoreClip,
};

[[nodiscard]] bool isGridActivationNativeEvent(const QByteArray& eventType, const void* message);
[[nodiscard]] MirrorNativeEventKind classifyMirrorNativeEvent(const QByteArray& eventType, const void* message);

struct MirrorSizingParams {
    double aspect = 0.0;
    qreal devicePixelRatio = 1.0;
    QSize leastClient;
    QMargins reserved;
};

[[nodiscard]] bool shapeMirrorNativeSizing(const QQuickWindow& window, const void* message,
                                           const MirrorSizingParams& params, QRect& lastProposal);

}
