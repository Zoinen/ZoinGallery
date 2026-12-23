#import <AppKit/AppKit.h>
#include <QQuickItem>
#include <QQuickView>
#include <QTest>
#include <QSignalSpy>

// AppKit has no public initializer for a direct screen contact.
@interface ZoinTestDirectContact : NSObject
@property NSPoint point;
@end
@implementation ZoinTestDirectContact
- (NSTouchType)type { return NSTouchTypeDirect; }
- (NSPoint)locationInView:(NSView *)view { return self.point; }
@end

@interface ZoinTestContactEvent : NSEvent
@property (copy) NSSet *contacts;
@property double sampleTime;
@end
@implementation ZoinTestContactEvent
- (NSSet *)touchesMatchingPhase:(NSTouchPhase)phase inView:(NSView *)view { return self.contacts; }
- (NSTimeInterval)timestamp { return self.sampleTime; }
- (NSEventType)type { return NSEventTypeDirectTouch; }
@end

void exerciseMacDirectPinch(QQuickView &window, QQuickItem *viewport)
{
    NSView *view = reinterpret_cast<NSView *>(window.winId());
    NSGestureRecognizer *pinch = nil;
    for (NSGestureRecognizer *recognizer in view.gestureRecognizers) {
        if ([recognizer isKindOfClass:NSClassFromString(@"ZoinViewerDirectTouch")])
            pinch = recognizer;
    }
    QVERIFY(pinch);
    QCOMPARE(pinch.allowedTouchTypes, NSTouchTypeMaskDirect);
    auto *a = [[ZoinTestDirectContact new] autorelease];
    auto *b = [[ZoinTestDirectContact new] autorelease];
    auto *event = [[ZoinTestContactEvent new] autorelease];
    event.contacts = [NSSet setWithObjects:a, b, nil];
    auto nativePoint = [&](qreal x, qreal y) {
        return NSMakePoint(NSMinX(view.bounds) + x * NSWidth(view.bounds) / window.width(),
               NSMinY(view.bounds) + (view.isFlipped ? y : window.height() - y)
                                  * NSHeight(view.bounds) / window.height());
    };
    auto deliver = [&] { [NSApp sendAction:pinch.action to:pinch.target from:pinch]; };
    NSClickGestureRecognizer *doubleTap = nil;
    for (NSGestureRecognizer *candidate in view.gestureRecognizers) {
        if ([candidate isKindOfClass:[NSClickGestureRecognizer class]] && candidate.target == pinch)
            doubleTap = (NSClickGestureRecognizer *)candidate;
    }
    QVERIFY(doubleTap);
    QCOMPARE(doubleTap.numberOfClicksRequired, 2);
    QCOMPARE(doubleTap.numberOfTouchesRequired, 1);
    QCOMPARE(doubleTap.allowedTouchTypes, NSTouchTypeMaskDirect);
    auto *panel = viewport->findChild<QQuickItem *>("testPanel");
    QVERIFY(panel);
    NSGestureRecognizer *panelTap = nil;
    for (NSGestureRecognizer *candidate in view.gestureRecognizers) {
        if ([candidate isKindOfClass:NSClassFromString(@"ZoinPanelDoubleTap")])
            panelTap = candidate;
    }
    QVERIFY(panelTap);
    QSignalSpy panelTaps(panel, SIGNAL(doubleTapped(QPointF)));
    a.point = nativePoint(20, 70);
    QVERIFY(![panelTap.delegate gestureRecognizer:panelTap shouldReceiveTouch:(NSTouch *)a]);
    a.point = nativePoint(160, 70);
    QVERIFY([panelTap.delegate gestureRecognizer:panelTap shouldReceiveTouch:(NSTouch *)a]);
    [NSApp sendAction:panelTap.action to:panelTap.target from:panelTap];
    QCOMPARE(panelTaps.count(), 1);
    QVERIFY(QLineF(panelTaps.first().first().toPointF(), QPointF(40, 30)).length() < 0.01);
    QSignalSpy doubleClicks(viewport, SIGNAL(closeRequested()));
    QVERIFY([doubleTap.delegate gestureRecognizer:doubleTap shouldAttemptToRecognizeWithEvent:event]);
    NSEvent *mouse = [NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:NSZeroPoint
        modifierFlags:0 timestamp:0 windowNumber:view.window.windowNumber context:nil
        eventNumber:1 clickCount:2 pressure:1];
    QVERIFY(![pinch.delegate gestureRecognizer:pinch shouldAttemptToRecognizeWithEvent:mouse]);
    QVERIFY(![doubleTap.delegate gestureRecognizer:doubleTap shouldAttemptToRecognizeWithEvent:mouse]);
    [NSApp sendAction:doubleTap.action to:doubleTap.target from:doubleTap];
    QCOMPARE(doubleClicks.count(), 1);
    QTest::mouseDClick(&window, Qt::LeftButton, Qt::NoModifier, QPoint(240, 200));
    QCOMPARE(doubleClicks.count(), 2);
    a.point = nativePoint(250, 200);
    b.point = nativePoint(350, 200);
    auto *image = viewport->property("image").value<QQuickItem *>();
    QVERIFY(image);
    const qreal scale = viewport->property("zoomScale").toReal();
    const QPointF anchor = (QPointF(300, 200) - image->position()) / scale;
    [pinch touchesBeganWithEvent:event];
    deliver();
    QVERIFY(viewport->property("directPinchActive").toBool());
    a.point = nativePoint(270, 230);
    b.point = nativePoint(370, 230);
    [pinch touchesMovedWithEvent:event];
    deliver();
    QVERIFY(QLineF(image->position() + anchor * scale, QPointF(320, 230)).length() < 0.01);
    a.point = nativePoint(210, 220);
    b.point = nativePoint(410, 220);
    [pinch touchesMovedWithEvent:event];
    deliver();
    QCOMPARE(viewport->property("zoomScale").toReal(), 2 * scale);
    QVERIFY(QLineF(image->position() + anchor * (2 * scale), QPointF(310, 220)).length() < 0.01);
    [pinch touchesEndedWithEvent:event];
    deliver();
    QVERIFY(!viewport->property("directPinchActive").toBool());
    [pinch reset];
    event.contacts = [NSSet setWithObject:a];
    event.sampleTime = 1.0;
    a.point = nativePoint(210, 220);
    [pinch touchesBeganWithEvent:event];
    deliver();
    event.sampleTime = 1.04;
    a.point = nativePoint(250, 220);
    [pinch touchesMovedWithEvent:event];
    deliver();
    QVERIFY(viewport->property("directPanActive").toBool());
    event.sampleTime = 1.06;
    a.point = nativePoint(270, 220);
    [pinch touchesMovedWithEvent:event];
    deliver();
    const qreal release = image->x();
    [pinch touchesEndedWithEvent:event];
    deliver();
    QVERIFY(!viewport->property("directTouchActive").toBool());
    auto *animation = viewport->property("xAnimation").value<QObject *>();
    QVERIFY(animation);
    QVERIFY(qAbs(animation->property("to").toReal() - release - 250.0) < 0.1);
    // A new contact catches the coast, even before the next drag begins.
    [pinch reset];
    event.sampleTime = 1.07;
    [pinch touchesBeganWithEvent:event];
    deliver();
    QVERIFY(!viewport->property("panCoasting").toBool());
    event.sampleTime = 1.25;
    [pinch touchesEndedWithEvent:event];
    deliver();
    QVERIFY(!viewport->property("panCoasting").toBool());
    event.contacts = nil;
}
