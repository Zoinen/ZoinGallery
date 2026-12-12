#include "ViewerWheelAreaNative.h"

#include <QtGlobal>

#ifdef Q_OS_MACOS
#include <QGuiApplication>
#include <QLineF>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStyleHints>
#include <deque>

#import <AppKit/AppKit.h>

static QPointF localTouchPoint(QQuickItem *target, NSView *view, NSTouch *touch)
{
    NSPoint pos = [touch locationInView:view];
    NSRect bounds = view.bounds;
    const qreal x = (pos.x - NSMinX(bounds)) / NSWidth(bounds);
    const qreal y = (pos.y - NSMinY(bounds)) / NSHeight(bounds);
    auto *window = target->window();
    return target->mapFromScene({x * window->width(), (view.isFlipped ? y : 1 - y) * window->height()});
}

@interface ZoinPanelDoubleTap : NSClickGestureRecognizer <NSGestureRecognizerDelegate> {
@public
    QPointer<QQuickItem> panelArea;
    QPointF lastContact;
}
@end

@implementation ZoinPanelDoubleTap
- (BOOL)gestureRecognizer:(NSGestureRecognizer *)recognizer shouldAttemptToRecognizeWithEvent:(NSEvent *)event
{
    return event.type == NSEventTypeDirectTouch;
}

- (BOOL)gestureRecognizer:(NSGestureRecognizer *)recognizer shouldReceiveTouch:(NSTouch *)touch
{
    if (touch.type != NSTouchTypeDirect || !panelArea || !panelArea->window()
            || !panelArea->isVisible() || !panelArea->isEnabled())
        return NO;
    const QPointF point = localTouchPoint(panelArea, self.view, touch);
    if (!panelArea->contains(point))
        return NO;
    lastContact = point;
    return YES;
}

- (void)openTappedEntry:(id)sender
{
    if (panelArea && panelArea->isEnabled() && panelArea->isVisible())
        QMetaObject::invokeMethod(panelArea, "doubleTapped", Q_ARG(QPointF, lastContact));
}
@end

void *installPanelDoubleTap(QQuickWindow *window, QQuickItem *target)
{
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return nullptr;
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    if (!view)
        return nullptr;
    auto *tap = [[ZoinPanelDoubleTap alloc] initWithTarget:nil action:@selector(openTappedEntry:)];
    tap->panelArea = target;
    tap.target = tap;
    tap.allowedTouchTypes = NSTouchTypeMaskDirect;
    tap.numberOfTouchesRequired = 1;
    tap.numberOfClicksRequired = 2;
    tap.delegate = tap;
    [view addGestureRecognizer:tap];
    return tap;
}

void removePanelDoubleTap(void *handle)
{
    auto *tap = static_cast<ZoinPanelDoubleTap *>(handle);
    [tap.view removeGestureRecognizer:tap];
    [tap release];
}

// Sidecar direct contacts have view positions. A magnify event alone only
// describes a scale change and may keep reporting the initial cursor position.
@interface ZoinViewerDirectTouch : NSGestureRecognizer <NSGestureRecognizerDelegate> {
@public
    QPointer<QQuickItem> target;
    NSClickGestureRecognizer *doubleTap;
    std::deque<std::pair<double, QPointF>> panSamples;
    bool panning;
    bool pinching;
    bool pending;
    QPointF firstPoint, secondPoint, panDelta, velocity;
    QPointF pinchBeginFirst, pinchBeginSecond;
    NSPoint location;
}
@end

@implementation ZoinViewerDirectTouch
- (QPointF)itemPoint:(NSTouch *)touch
{
    return localTouchPoint(target, self.view, touch);
}

// Mouse clicks belong to the viewport's Qt MouseArea. Only enroll these
// recognizers in direct-touch streams from AppKit.
- (BOOL)gestureRecognizer:(NSGestureRecognizer *)recognizer shouldAttemptToRecognizeWithEvent:(NSEvent *)event
{
    return event.type == NSEventTypeDirectTouch;
}

- (void)handleDoubleTap:(NSClickGestureRecognizer *)sender
{
    if (target && target->isVisible() && target->isEnabled())
        QMetaObject::invokeMethod(target, "closeRequested");
}

- (BOOL)gestureRecognizer:(NSGestureRecognizer *)recognizer shouldReceiveTouch:(NSTouch *)touch
{
    return touch.type == NSTouchTypeDirect && target && target->window()
        && target->isVisible() && target->isEnabled()
        && target->contains([self itemPoint:touch]);
}

- (NSPoint)locationInView:(NSView *)view
{
    return [self.view convertPoint:location toView:view];
}

// AppKit arbitrates competing recognizers before sending their actions.
- (void)deliver:(id)sender
{
    if (!pending || !target)
        return;
    pending = false;
    if (pinching) {
        if (!target->property("directPinchActive").toBool())
            QMetaObject::invokeMethod(target, "directPinchSample",
                                      Q_ARG(QPointF, pinchBeginFirst), Q_ARG(QPointF, pinchBeginSecond));
        QMetaObject::invokeMethod(target, "directPinchSample",
                                  Q_ARG(QPointF, firstPoint), Q_ARG(QPointF, secondPoint));
    } else if (panning) {
        const QPointF delta = panDelta;
        panDelta = {};
        QMetaObject::invokeMethod(target, "directPanBy", Q_ARG(QPointF, delta));
    } else if (target->property("directTouchActive").toBool()) {
        QMetaObject::invokeMethod(target, "endDirectTouch", Q_ARG(QPointF, velocity));
    }
}

- (void)sample:(NSEvent *)event
{
    if (!target || !target->window() || !target->isVisible())
        return;
    NSArray<NSTouch *> *touches = [event touchesMatchingPhase:NSTouchPhaseTouching inView:self.view].allObjects;
    if (touches.count == 1 && touches[0].type == NSTouchTypeDirect && !pinching
            && !target->property("zoomFitView").toBool()) {
        const QPointF point = [self itemPoint:touches[0]];
        const double time = event.timestamp;
        if (panSamples.empty()) {
            panSamples.emplace_back(time, point);
            if (target->property("panCoasting").toBool()) {
                location = [touches[0] locationInView:self.view];
                pending = panning = true;
                self.state = NSGestureRecognizerStateBegan;
            }
            return;
        }
        if (!panning && QLineF(panSamples.front().second, point).length()
                < QGuiApplication::styleHints()->startDragDistance())
            return;
        const QPointF delta = point - panSamples.back().second;
        const bool begin = !panning;
        location = [touches[0] locationInView:self.view];
        panning = true;
        pending = true;
        panDelta += delta;
        while (!panSamples.empty() && time - panSamples.front().first > 0.1)
            panSamples.pop_front();
        panSamples.emplace_back(time, point);
        self.state = begin ? NSGestureRecognizerStateBegan : NSGestureRecognizerStateChanged;
        return;
    }
    if (touches.count != 2 || touches[0].type != NSTouchTypeDirect || touches[1].type != NSTouchTypeDirect)
        return;
    const QPointF first = [self itemPoint:touches[0]];
    const QPointF second = [self itemPoint:touches[1]];
    const bool begin = !panning && !pinching;
    if (begin && (!target->contains(first) || !target->contains(second)))
        return;
    if (!pinching) {
        pinchBeginFirst = first;
        pinchBeginSecond = second;
    }
    const NSPoint a = [touches[0] locationInView:self.view];
    const NSPoint b = [touches[1] locationInView:self.view];
    location = NSMakePoint((a.x + b.x) / 2, (a.y + b.y) / 2);
    firstPoint = first;
    secondPoint = second;
    pending = true;
    pinching = true;
    panning = false;
    panSamples.clear();
    self.state = begin ? NSGestureRecognizerStateBegan : NSGestureRecognizerStateChanged;
}

- (void)touchesBeganWithEvent:(NSEvent *)event { [self sample:event]; }
- (void)touchesMovedWithEvent:(NSEvent *)event { [self sample:event]; }

- (void)endTrackingAt:(double)time
{
    velocity = {};
    if (time > 0 && panSamples.size() >= 2 && time - panSamples.back().first < 0.08) {
        const double elapsed = time - panSamples.front().first;
        if (elapsed > 0)
            velocity = (panSamples.back().second - panSamples.front().second) / elapsed;
    }
    panning = false;
    pinching = false;
    panSamples.clear();
    panDelta = {};
    pending = true;
}

- (void)touchesEndedWithEvent:(NSEvent *)event
{
    const bool recognized = panning || pinching;
    [self endTrackingAt:event.timestamp];
    self.state = recognized ? NSGestureRecognizerStateEnded : NSGestureRecognizerStateFailed;
}

- (void)touchesCancelledWithEvent:(NSEvent *)event
{
    const bool recognized = panning || pinching;
    [self endTrackingAt:0];
    self.state = recognized ? NSGestureRecognizerStateCancelled : NSGestureRecognizerStateFailed;
}

- (void)reset
{
    [self endTrackingAt:0];
    [self deliver:nil];
    [super reset];
}
@end

void *installViewerDirectTouch(QQuickWindow *window, QQuickItem *target)
{
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return nullptr;
    NSView *view = reinterpret_cast<NSView *>(window->winId());
    if (!view)
        return nullptr;
    auto *pinch = [[ZoinViewerDirectTouch alloc] initWithTarget:nil action:nil];
    pinch->target = target;
    pinch.allowedTouchTypes = NSTouchTypeMaskDirect;
    pinch.delegate = pinch;
    pinch.target = pinch;
    pinch.action = @selector(deliver:);
    pinch->doubleTap = [[NSClickGestureRecognizer alloc] initWithTarget:pinch action:@selector(handleDoubleTap:)];
    pinch->doubleTap.allowedTouchTypes = NSTouchTypeMaskDirect;
    pinch->doubleTap.numberOfTouchesRequired = 1;
    pinch->doubleTap.numberOfClicksRequired = 2;
    pinch->doubleTap.delegate = pinch;
    [view addGestureRecognizer:pinch->doubleTap];
    [view addGestureRecognizer:pinch];
    return pinch;
}

void removeViewerDirectTouch(void *handle)
{
    auto *pinch = static_cast<ZoinViewerDirectTouch *>(handle);
    if (!pinch)
        return;
    [pinch->doubleTap.view removeGestureRecognizer:pinch->doubleTap];
    [pinch->doubleTap release];
    [pinch.view removeGestureRecognizer:pinch];
    [pinch endTrackingAt:0];
    [pinch deliver:nil];
    pinch->target.clear();
    [pinch release];
}

ViewerWheelNativeInfo currentViewerWheelNativeInfo()
{
    NSEvent *event = [NSApp currentEvent];
    if (!event || [event type] != NSEventTypeScrollWheel) {
        return {};
    }

    ViewerWheelNativeInfo info;
    info.valid = true;
    info.phase = int([event phase]);
    info.momentumPhase = int([event momentumPhase]);
    info.momentum = [event momentumPhase] != NSEventPhaseNone;
    return info;
}
#endif
