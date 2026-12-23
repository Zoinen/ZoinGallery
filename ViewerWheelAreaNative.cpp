#include "ViewerWheelAreaNative.h"

#include <QtGlobal>

#ifndef Q_OS_MACOS
void *installPanelDoubleTap(QQuickWindow *, QQuickItem *) { return nullptr; }
void removePanelDoubleTap(void *) {}
void *installViewerDirectTouch(QQuickWindow *, QQuickItem *) { return nullptr; }
void removeViewerDirectTouch(void *) {}

ViewerWheelNativeInfo currentViewerWheelNativeInfo()
{
    return {};
}
#endif
