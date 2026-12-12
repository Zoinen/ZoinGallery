#include "ViewerWheelArea.h"

#include "ViewerWheelAreaNative.h"

#include <QCoreApplication>
#include <QInputDevice>
#include <QMouseEvent>
#include <QQuickWindow>
#include <QWheelEvent>
#include <utility>

PanelDoubleTapArea::PanelDoubleTapArea(QQuickItem *parent)
    : QQuickItem(parent)
{
    connect(this, &QQuickItem::windowChanged, this, &PanelDoubleTapArea::updateRecognizer);
    connect(this, &QQuickItem::enabledChanged, this, &PanelDoubleTapArea::updateRecognizer);
    connect(this, &QQuickItem::visibleChanged, this, &PanelDoubleTapArea::updateRecognizer);
}

PanelDoubleTapArea::~PanelDoubleTapArea()
{
    removePanelDoubleTap(m_recognizer);
}

void PanelDoubleTapArea::updateRecognizer()
{
    removePanelDoubleTap(std::exchange(m_recognizer, nullptr));
    if (window() && isEnabled() && isVisible())
        m_recognizer = installPanelDoubleTap(window(), this);
}

ViewerWheelArea::ViewerWheelArea(QQuickItem *parent)
    : QQuickItem(parent)
{
    connect(this, &QQuickItem::windowChanged, this, &ViewerWheelArea::updateDirectTouchRecognizer);
    connect(this, &QQuickItem::visibleChanged, this, &ViewerWheelArea::updateDirectTouchRecognizer);
    connect(this, &QQuickItem::enabledChanged, this, &ViewerWheelArea::updateDirectTouchRecognizer);
    setAcceptedMouseButtons(Qt::AllButtons);
    // This overlay handles wheels only. Accepting hover would hide the
    // underlying scrollbar hover targets and prevent their reveal behavior.
}

ViewerWheelArea::~ViewerWheelArea()
{
    removeViewerDirectTouch(std::exchange(m_directTouchRecognizer, nullptr));
}

void ViewerWheelArea::setDirectTouchTarget(QQuickItem *target)
{
    if (m_directTouchTarget == target)
        return;
    m_directTouchTarget = target;
    updateDirectTouchRecognizer();
    emit directTouchTargetChanged();
}

void ViewerWheelArea::updateDirectTouchRecognizer()
{
    removeViewerDirectTouch(std::exchange(m_directTouchRecognizer, nullptr));
    m_directTouchRecognizer = window() && isVisible() && isEnabled() && m_directTouchTarget
            ? installViewerDirectTouch(window(), m_directTouchTarget) : nullptr;
}

void ViewerWheelArea::mousePressEvent(QMouseEvent *event)
{
    event->ignore();
}

void ViewerWheelArea::mouseMoveEvent(QMouseEvent *event)
{
    event->ignore();
}

void ViewerWheelArea::mouseReleaseEvent(QMouseEvent *event)
{
    event->ignore();
}

void ViewerWheelArea::wheelEvent(QWheelEvent *event)
{
    if (m_directTouchTarget && m_directTouchTarget->property("directTouchActive").toBool()) {
        event->accept();
        return;
    }
    if (event->modifiers() == Qt::ControlModifier
            || event->modifiers().testFlag(Qt::AltModifier)
            || (event->buttons() & Qt::LeftButton)) {
        emit wheelForwarded();
        // Qt's Windows pointer handler reports Alt+vertical-wheel on X.
        const QPoint delta = event->angleDelta();
        const int zoomDelta = delta.y() != 0 ? delta.y()
            : event->modifiers().testFlag(Qt::AltModifier) ? delta.x() : 0;
        emit zoomWheelReceived(zoomDelta,
                               int(event->modifiers()),
                               int(event->buttons()));
        // The QML handler invokes FlickableZoomable's original wheel math.
        // Accept here so a backend that does propagate ignored wheel events
        // to lower siblings cannot apply the same zoom a second time.
        event->accept();
        return;
    }

    const QPoint pixelDelta = event->pixelDelta();
    const QPoint angleDelta = event->angleDelta();
    const QInputDevice *eventDevice = event->device();
    const ViewerWheelNativeInfo nativeInfo = currentViewerWheelNativeInfo();

    emit wheelReceived(pixelDelta.x(),
                       pixelDelta.y(),
                       angleDelta.x(),
                       angleDelta.y(),
                       event->phase(),
                       int(event->modifiers()),
                       int(event->buttons()),
                       event->hasPixelDelta(),
                       event->inverted(),
                       int(event->source()),
                       eventDevice ? int(eventDevice->type()) : int(QInputDevice::DeviceType::Unknown),
                       nativeInfo.momentum,
                       nativeInfo.valid ? nativeInfo.phase : 0,
                       nativeInfo.valid ? nativeInfo.momentumPhase : 0);

    event->accept();
}
