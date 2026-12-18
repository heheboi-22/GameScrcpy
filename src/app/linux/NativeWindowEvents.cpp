// Linux native window event stubs for GridWindow and MirrorWindow.
#include "NativeWindowEvents.h"

namespace gs::app {

bool isGridActivationNativeEvent(const QByteArray&, const void*)
{
    return false;
}

MirrorNativeEventKind classifyMirrorNativeEvent(const QByteArray&, const void*)
{
    return MirrorNativeEventKind::None;
}

bool shapeMirrorNativeSizing(const QQuickWindow&, const void*, const MirrorSizingParams&, QRect&)
{
    return false;
}

}
