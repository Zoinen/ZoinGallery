#ifndef VIEWERWHEELAREANATIVE_H
#define VIEWERWHEELAREANATIVE_H

class QQuickWindow;
class QQuickItem;
void *installPanelDoubleTap(QQuickWindow *window, QQuickItem *target);
void removePanelDoubleTap(void *recognizer);
void *installViewerDirectTouch(QQuickWindow *window, QQuickItem *target);
void removeViewerDirectTouch(void *recognizer);

struct ViewerWheelNativeInfo
{
    bool valid = false;
    bool momentum = false;
    int phase = 0;
    int momentumPhase = 0;
};

ViewerWheelNativeInfo currentViewerWheelNativeInfo();

#endif // VIEWERWHEELAREANATIVE_H
