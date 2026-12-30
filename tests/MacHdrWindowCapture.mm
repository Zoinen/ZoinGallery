#include "MacHdrWindowCapture.h"

#import <AppKit/AppKit.h>
#import <ImageIO/ImageIO.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include <QQuickWindow>
#include <QColorSpace>
#include <QSemaphore>
#include <QTest>
#include <QtCore/private/qcore_mac_p.h>
#include <memory>

bool canCaptureMacHdrHighlights(QQuickWindow *window)
{
    if (!window || !window->isExposed() || !CGPreflightScreenCaptureAccess())
        return false;
    auto *view = reinterpret_cast<NSView *>(window->winId());
    return view.window.screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1.01;
}

QImage captureMacHdrWindow(CGWindowID number, QSize size, const QString &tiffPath)
{
    struct Result { QSemaphore done; QCFType<CGImageRef> image; };
    auto result = std::make_shared<Result>();
    [SCShareableContent getShareableContentExcludingDesktopWindows:YES onScreenWindowsOnly:NO completionHandler:^(SCShareableContent *content, NSError *) {
        for (SCWindow *w in content.windows) {
            if (w.windowID != number) continue;
            auto filter = [[[SCContentFilter alloc] initWithDesktopIndependentWindow:w] autorelease];
            auto config = [SCStreamConfiguration streamConfigurationWithPreset:SCStreamConfigurationPresetCaptureHDRScreenshotCanonicalDisplay];
            config.ignoreShadowsSingleWindow = YES;
            config.showsCursor = NO;
            config.width = size.width();
            config.height = size.height();
            [SCScreenshotManager captureImageWithFilter:filter configuration:config completionHandler:^(CGImageRef image, NSError *) {
                if (image) result->image = CGImageRetain(image);
                result->done.release();
            }];
            return;
        }
        result->done.release();
    }];
    if (!QTest::qWaitFor([&]{ return result->done.available(); }, 5000) || !result->image) return {};
    result->done.acquire();
    QImage image(size, QImage::Format_RGBA32FPx4_Premultiplied);
    QCFType<CGColorSpaceRef> linear = CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB);
    QCFType<CGContextRef> context = CGBitmapContextCreate(image.bits(), size.width(), size.height(), 32,
        image.bytesPerLine(), linear, kCGBitmapFloatComponents | kCGBitmapByteOrder32Little | kCGImageAlphaPremultipliedLast);
    if (!context) return {};
    // Overwrite the float bitmap. Source-over can blend uninitialized NaNs
    // from the destination into otherwise finite screenshot channels.
    CGContextSetBlendMode(context, kCGBlendModeCopy);
    CGContextDrawImage(context, CGRectMake(0,0,size.width(),size.height()), result->image);
    if (!tiffPath.isEmpty()) {
        QCFType<CGImageRef> floatImage = CGBitmapContextCreateImage(context);
        QCFType<CGImageDestinationRef> dest = CGImageDestinationCreateWithURL(
            (CFURLRef)[NSURL fileURLWithPath:tiffPath.toNSString()], CFSTR("public.tiff"), 1, nullptr);
        if (!dest) return {};
        CGImageDestinationAddImage(dest, floatImage, nullptr);
        if (!CGImageDestinationFinalize(dest)) return {};
    }
    image.setColorSpace(QColorSpace(QColorSpace::SRgbLinear));
    return image;
}

QImage captureMacHdrWindow(QQuickWindow *window)
{
    if (@available(macOS 15.0, *)) {
        if (!CGPreflightScreenCaptureAccess() || !window || !window->isExposed())
            return {};
        auto *view = reinterpret_cast<NSView *>(window->winId());
        auto *nativeWindow = view.window;
        const NSRect frame = nativeWindow.frame;
        const NSRect content = [nativeWindow convertRectToScreen:[view convertRect:view.bounds toView:nil]];
        const QSize pixels = window->size() * window->devicePixelRatio();
        if (NSIsEmptyRect(content) || pixels.isEmpty())
            return {};
        const qreal horizontalScale = pixels.width() / NSWidth(content);
        const qreal verticalScale = pixels.height() / NSHeight(content);
        const QSize fullSize(qRound(NSWidth(frame) * horizontalScale),
                             qRound(NSHeight(frame) * verticalScale));
        const QPoint origin(qRound((NSMinX(content) - NSMinX(frame)) * horizontalScale),
                            qRound((NSMaxY(frame) - NSMaxY(content)) * verticalScale));
        const auto fullFrame = captureMacHdrWindow(CGWindowID(nativeWindow.windowNumber), fullSize);
        return fullFrame.isNull() ? fullFrame : fullFrame.copy(QRect(origin, pixels));
    }
    return {};
}
