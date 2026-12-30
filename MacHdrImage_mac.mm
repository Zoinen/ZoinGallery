#include "MacHdrImage.h"
#include "MacTiffGainMap.h"
#include "Decoders/JpegGainMap.h"
#include "Decoders/PagedImageDocument.h"
#include <ZoinGallery/GallerySession.h>
#include <ZoinGallery/ImageSourceProvider.h>

#import <AppKit/AppKit.h>
#import <CoreImage/CoreImage.h>
#import <ImageIO/ImageIO.h>
#import <QuartzCore/QuartzCore.h>

#include <QEvent>
#include <QCache>
#include <QFutureWatcher>
#include <QFileInfo>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QScreen>
#include <QtGui/qscreen_platform.h>
#include <QThreadPool>
#include <QUrl>
#include <QtConcurrentRun>
#include <QtCore/private/qcore_mac_p.h>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <QMutex>
#include <QHash>
#include <QSGTextureProvider>
#include <QSGNode>
#include <QTimer>
#include <QSet>
#include <QtQuick/private/qquickwindow_p.h>
#import <Metal/Metal.h>

namespace ZoinGallery {
namespace {

struct HdrImage {
    QSharedPointer<ImageSourceLease> lease;
    QCFType<CGImageRef> image;
    int orientation = 1;
    QString format;
    float headroom = 1;
    QCFType<CFTypeRef> coreImage;
    bool knownSdr = false;

    bool valid() const { return image || coreImage; }
    bool isOpaque() const
    {
        if (image) {
            const auto alpha = CGImageGetAlphaInfo(image);
            return alpha == kCGImageAlphaNone || alpha == kCGImageAlphaNoneSkipFirst
                || alpha == kCGImageAlphaNoneSkipLast;
        }
        return ![input().properties[(NSString *)kCGImagePropertyHasAlpha] boolValue];
    }

    CIImage *input() const
    {
        return coreImage ? (CIImage *)static_cast<CFTypeRef>(coreImage)
                         : [CIImage imageWithCGImage:image];
    }
};

HdrImage decodeCoreImage(const QString &path, const QString &format) API_AVAILABLE(macos(15.0))
{
    const auto url = QUrl::fromLocalFile(path).toNSURL();
    auto *image = [CIImage imageWithContentsOfURL:url options:@{kCIImageExpandToHDR: @YES}];
    if (!image || image.contentHeadroom <= 1)
        return {};

    const auto orientation = [image.properties[(NSString *)kCGImagePropertyOrientation] intValue];
    return {{}, {}, orientation, format, image.contentHeadroom,
            QCFType<CFTypeRef>::constructFromGet((CFTypeRef)image)};
}

float floatImageHeadroom(CGImageRef image)
{
    QCFType<CGColorSpaceRef> linear(
        CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB));
    auto *input = [CIImage imageWithCGImage:image];
    const auto rect = input.extent;
    auto *maximum = [input imageByApplyingFilter:@"CIAreaMaximum"
        withInputParameters:@{kCIInputExtentKey: [CIVector vectorWithCGRect:rect]}];
    float rgba[4]{};
    static auto *context = [[CIContext alloc] initWithOptions:nil];
    [context render:maximum toBitmap:rgba rowBytes:sizeof(rgba)
              bounds:maximum.extent format:kCIFormatRGBAf colorSpace:linear];
    return std::max({rgba[0], rgba[1], rgba[2]});
}

HdrImage decode(const QString &path, QSharedPointer<ImageSourceLease> lease)
{
    @autoreleasepool {
        if (@available(macOS 15.0, *)) {
            const auto ext = QFileInfo(path).suffix().toLower();
            QString format;
            if (ext == QStringLiteral("dng"))
                format = QStringLiteral("raw-hdr");
            else if (ext == QStringLiteral("avif") ? avifHasIsoGainMap(path) : jpegHasIsoGainMap(path))
                format = QStringLiteral("iso-gain-map");
            if (!format.isEmpty()) {
                auto result = decodeCoreImage(path, format);
                if (result.valid()) {
                    result.lease = std::move(lease);
                    return result;
                }
            }
        }
        if (@available(macOS 14.0, *)) {
            const auto url = QUrl::fromLocalFile(path).toNSURL();
            QCFType<CGImageSourceRef> source(CGImageSourceCreateWithURL((CFURLRef)url, nullptr));
            if (!source)
                return {};
            const auto index = CGImageSourceGetPrimaryImageIndex(source);
            QCFType<CFDictionaryRef> properties(CGImageSourceCopyPropertiesAtIndex(source, index, nullptr));
            auto *metadata = (NSDictionary *)static_cast<CFDictionaryRef>(properties);
            const auto orientation = [metadata[(NSString *)kCGImagePropertyOrientation] intValue];
            QCFType<CFDictionaryRef> gainMap;
            if (@available(macOS 15.0, *))
                gainMap = CGImageSourceCopyAuxiliaryDataInfoAtIndex(source, index, kCGImageAuxiliaryDataTypeISOGainMap);
            const bool isoGainMap = bool(gainMap);
            if (!gainMap)
                gainMap = CGImageSourceCopyAuxiliaryDataInfoAtIndex(source, index, kCGImageAuxiliaryDataTypeHDRGainMap);

            auto *options = @{ (NSString *)kCGImageSourceDecodeRequest: (NSString *)kCGImageSourceDecodeToHDR };
            QCFType<CGImageRef> image(CGImageSourceCreateImageAtIndex(source, index, (CFDictionaryRef)options));
            if (!image)
                return {};
            const auto colorSpace = CGImageGetColorSpace(image);
            float headroom = 0;
            if (@available(macOS 15.0, *))
                headroom = CGImageGetContentHeadroom(image);
            const bool floatPixels = CGImageGetBitmapInfo(image) & kCGBitmapFloatComponents;
            const bool hdrTransfer = colorSpace && CGColorSpaceUsesITUR_2100TF(colorSpace);
            const bool pq = colorSpace && CGColorSpaceIsPQBased(colorSpace);
            const bool hlg = colorSpace && CGColorSpaceIsHLGBased(colorSpace);
            const bool extended = colorSpace && CGColorSpaceUsesExtendedRange(colorSpace);
            const auto type = CGImageSourceGetType(source);
            if (headroom <= 1 && !hdrTransfer && !gainMap && type && CFEqual(type, CFSTR("public.tiff"))) {
                if (auto expanded = createTiffGainMapImage(path, image, headroom))
                    return {std::move(lease), QCFType<CGImageRef>(expanded), orientation,
                            QStringLiteral("iso-gain-map"), headroom};
            }
            if (headroom <= 1) {
                if (@available(macOS 26.0, *)) {
                    if (gainMap || hdrTransfer || floatPixels)
                        headroom = CGImageCalculateContentHeadroom(image);
                } else if (floatPixels) {
                    headroom = floatImageHeadroom(image);
                }
            }
            if (headroom <= 1 && !gainMap && !hdrTransfer) {
                HdrImage sdr;
                sdr.knownSdr = true;
                return sdr;
            }
            QString format;
            if (gainMap)
                format = isoGainMap ? QStringLiteral("iso-gain-map") : QStringLiteral("apple-gain-map");
            else if (pq)
                format = QStringLiteral("pq");
            else if (hlg)
                format = QStringLiteral("hlg");
            else if (floatPixels && extended)
                format = QStringLiteral("linear");
            else
                format = QStringLiteral("extended-range");
            return {std::move(lease), image, orientation, format, headroom};
        }
        return {};
    }
}

QThreadPool *photoPool(bool background, bool render = false)
{
    static QThreadPool decoder, renderer, prefetch;
    static const bool configured = [] {
        decoder.setMaxThreadCount(2);
        renderer.setMaxThreadCount(1);
        prefetch.setMaxThreadCount(1);
        prefetch.setThreadPriority(QThread::LowPriority);
        return true;
    }();
    Q_UNUSED(configured);
    return background ? &prefetch : render ? &renderer : &decoder;
}

bool equalSpace(CGColorSpaceRef left, CGColorSpaceRef right)
{
    return left == right || (left && right && CFEqual(left, right));
}

struct OutputProfile {
    QCFType<CGColorSpaceRef> base;
    QCFType<CGColorSpaceRef> extended;
    QCFType<CGColorSpaceRef> linear;
    MacHdrImage::TransferCurve curve{};
};

bool hasHdrLayerConfiguration(CAMetalLayer *layer, const OutputProfile &profile, float contentHeadroom)
{
    if (!layer || layer.pixelFormat != MTLPixelFormatRGBA16Float
            || !equalSpace(layer.colorspace, profile.extended) || !layer.wantsExtendedDynamicRangeContent)
        return false;
    if (@available(macOS 15.0, *)) {
        if (![layer.toneMapMode isEqualToString:CAToneMapModeNever])
            return false;
    }
    if (@available(macOS 26.0, *)) {
        return layer.contentsHeadroom == contentHeadroom
            && [layer.preferredDynamicRange isEqualToString:CADynamicRangeHigh];
    }
    return true;
}

std::shared_ptr<OutputProfile> makeProfile(CGColorSpaceRef base)
{
    auto profile = std::make_shared<OutputProfile>();
    profile->base = QCFType<CGColorSpaceRef>::constructFromGet(base);
    profile->extended = CGColorSpaceCreateExtended(base);
    profile->linear = CGColorSpaceCreateExtendedLinearized(base);
    if (!profile->extended || !profile->linear)
        return {};
    for (int i = 0; i < MacHdrImage::CurveSamples; ++i) {
        // Linear samples below white, logarithmic samples above white.
        const double sample = i / 128.0;
        const double value = i <= 128 ? sample * sample : std::exp2((i - 128) / 32.0);
        const CGFloat rgba[] = {value, value, value, 1};
        QCFType<CGColorRef> source(CGColorCreate(profile->linear, rgba));
        QCFType<CGColorRef> encoded(CGColorCreateCopyByMatchingToColorSpace(
            profile->extended, kCGRenderingIntentRelativeColorimetric, source, nullptr));
        if (!encoded || CGColorGetNumberOfComponents(encoded) != 4)
            return {};
        const auto *components = CGColorGetComponents(encoded);
        for (int c = 0; c < 3; ++c) {
            if (!std::isfinite(components[c]))
                return {};
            profile->curve[i][c] = float(components[c]);
        }
    }
    if (profile->curve.back()[0] <= 1 || profile->curve.back()[1] <= 1
            || profile->curve.back()[2] <= 1)
        return {};
    return profile;
}

NSWindow *exposedNativeWindow(QQuickWindow *window)
{
    if (!window || !window->handle() || !window->isExposed())
        return nil;
    return reinterpret_cast<NSView *>(window->winId()).window;
}

bool hdrCapableWindow(const MacHdrImage *item)
{
    if (@available(macOS 14.0, *)) {
        auto *window = item->window();
        if (!item->isVisible() || !window
                || QGuiApplication::platformName() != QStringLiteral("cocoa"))
            return false;
        const auto *renderer = window->rendererInterface();
        auto api = renderer ? renderer->graphicsApi() : QSGRendererInterface::Unknown;
        if (!window->isExposed() && api == QSGRendererInterface::Unknown)
            api = QQuickWindow::graphicsApi();
        if (api != QSGRendererInterface::Metal)
            return false;
        auto *screen = exposedNativeWindow(window).screen;
        if (!screen && window->screen()) {
            auto *cocoaScreen = window->screen()->nativeInterface<QNativeInterface::QCocoaScreen>();
            screen = cocoaScreen ? cocoaScreen->nativeScreen() : nil;
        }
        return screen.maximumPotentialExtendedDynamicRangeColorComponentValue > 1.01;
    }
    return false;
}

bool exposedMetalWindow(const MacHdrImage *item)
{
    auto *window = item->window();
    return item->isVisible() && window && window->isExposed()
        && QGuiApplication::platformName() == QStringLiteral("cocoa") && window->rendererInterface()
        && window->rendererInterface()->graphicsApi() == QSGRendererInterface::Metal;
}

class WindowOutput final : public QObject
{
    Q_OBJECT
public:
    explicit WindowOutput(QQuickWindow *window) : QObject(window), window(window)
    {
        setObjectName(QStringLiteral("zoinPhotoEdrOutput"));
        connect(window, &QQuickWindow::beforeFrameBegin, this, [this] { configure(); },
                Qt::DirectConnection);
        const QPointer<WindowOutput> guard(this);
        screenObserver = [NSNotificationCenter.defaultCenter
            addObserverForName:NSApplicationDidChangeScreenParametersNotification object:nil
            queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification *) {
                if (guard)
                    emit guard->outputChanged();
            }];
    }

    static WindowOutput *get(QQuickWindow *window)
    {
        return static_cast<WindowOutput *>(window->findChild<QObject *>(QStringLiteral("zoinPhotoEdrOutput"),
                                                Qt::FindDirectChildrenOnly));
    }

    // Snapshot the real drawable's device and color space for offscreen Fit
    // work. Only refresh() may request EDR or change the native window tag.
    std::shared_ptr<OutputProfile> textureProfile()
    {
        auto *native = exposedNativeWindow(window);
        if (native.screen.maximumPotentialExtendedDynamicRangeColorComponentValue <= 1.01)
            return {};
        const auto proxy = QRhi::updateSwapChainProxyData(QRhi::Metal, window);
        device = static_cast<CAMetalLayer *>(proxy.reserved[0]).device;
        return device ? colorProfile(native) : nullptr;
    }

    void refresh(MacHdrImage *item, float contentHeadroom, bool keepOutput)
    {
        if (contentHeadroom > 0)
            clients.insert(item, contentHeadroom);
        else if (!keepOutput)
            clients.remove(item);
        else if (!clients.isEmpty() && !clients.contains(item)) {
            // A second visible slot can inherit an already requested HDR
            // surface when the old slot retires, even if its own photo is SDR.
            QMutexLocker lock(&mutex);
            if (pending && !configurationFailed)
                clients.insert(item, 1.f);
        }

        auto *nativeWindow = exposedNativeWindow(window);
        auto *screen = nativeWindow.screen;
        const float potential = screen.maximumPotentialExtendedDynamicRangeColorComponentValue;

        if (taggedWindow && (taggedWindow != nativeWindow || clients.isEmpty()
                || potential <= 1.01f)) {
            restoreProfile();
        }

        std::shared_ptr<OutputProfile> requested;
        if (!clients.isEmpty() && screen && potential > 1.01f) {
            CGColorSpaceRef base = taggedWindow
                ? (originalProfile ?: screen.colorSpace).CGColorSpace
                : nativeWindow.colorSpace.CGColorSpace;
            if (base && colorProfile(nativeWindow)) {
                if (!taggedWindow) {
                    taggedWindow = [nativeWindow retain];
                    if (!equalSpace(base, screen.colorSpace.CGColorSpace))
                        originalProfile = [nativeWindow.colorSpace retain];
                }
                if (!equalSpace(nativeWindow.colorSpace.CGColorSpace, profile->extended)) {
                    nativeWindow.colorSpace = [[[NSColorSpace alloc]
                        initWithCGColorSpace:profile->extended] autorelease];
                }
                if (equalSpace(nativeWindow.colorSpace.CGColorSpace, profile->extended))
                    requested = profile;
            } else if (taggedWindow) {
                restoreProfile();
            }
        }

        const float current = screen.maximumExtendedDynamicRangeColorComponentValue;
        headroom = std::isfinite(current) ? std::clamp(current, 1.f, 16.f) : 1.f;
        const auto proxy = QRhi::updateSwapChainProxyData(QRhi::Metal, window);
        auto *layer = static_cast<CAMetalLayer *>(proxy.reserved[0]);
        device = layer.device;
        QMutexLocker lock(&mutex);
        if (!requested)
            sdrColorSpace = QCFType<CGColorSpaceRef>::constructFromGet(nativeWindow.colorSpace.CGColorSpace);
        const float needed = clients.isEmpty() ? 1.f
            : *std::max_element(clients.cbegin(), clients.cend());
        const bool nativeTagChanged = requested && layer
            && !hasHdrLayerConfiguration(layer, *requested, needed);
        if (pending == requested && pendingContentHeadroom == needed && !nativeTagChanged)
            return;
        if (pending != requested || pendingContentHeadroom != needed)
            configurationFailed = false;
        pending = std::move(requested);
        pendingContentHeadroom = needed;
        window->update();
    }

    ~WindowOutput() override
    {
        [NSNotificationCenter.defaultCenter removeObserver:screenObserver];
        restoreProfile();
    }

    std::shared_ptr<OutputProfile> readyProfile()
    {
        QMutexLocker lock(&mutex);
        return confirmed == pending ? confirmed : nullptr;
    }

    bool awaitingProfile()
    {
        QMutexLocker lock(&mutex);
        return pending && pending != confirmed && !configurationFailed;
    }

    QQuickWindow *window;
    id<MTLDevice> device = nil;
    float headroom = 1;
    std::shared_ptr<OutputProfile> renderedProfile;

signals:
    void outputChanged();

private:
    std::shared_ptr<OutputProfile> colorProfile(NSWindow *native)
    {
        const auto base = taggedWindow ? (originalProfile ?: native.screen.colorSpace).CGColorSpace
                                       : native.colorSpace.CGColorSpace;
        if (base && (!profile || !equalSpace(base, profile->base)))
            profile = makeProfile(base);
        return base ? profile : nullptr;
    }

    void publish(const std::shared_ptr<OutputProfile> &request, float requestHeadroom,
                 const std::shared_ptr<OutputProfile> &applied)
    {
        QMutexLocker lock(&mutex);
        if (request != pending || requestHeadroom != pendingContentHeadroom)
            return;
        const bool failed = request && !applied;
        if (confirmed == applied && confirmedContentHeadroom == requestHeadroom
                && configurationFailed == failed)
            return;
        confirmed = applied;
        confirmedContentHeadroom = requestHeadroom;
        configurationFailed = failed;
        lock.unlock();
        emit outputChanged();
    }

    void restoreProfile()
    {
        if (taggedWindow)
            taggedWindow.colorSpace = originalProfile;
        [taggedWindow release];
        [originalProfile release];
        taggedWindow = nil;
        originalProfile = nil;
    }

    void configure()
    {
        std::shared_ptr<OutputProfile> requested;
        QCFType<CGColorSpaceRef> sdrProfile;
        float contentHeadroom;
        {
            QMutexLocker lock(&mutex);
            requested = pending;
            sdrProfile = sdrColorSpace;
            contentHeadroom = pendingContentHeadroom;
        }
        const auto request = requested;
        auto *chain = window->swapChain();
        auto *layer = chain && chain->rhi()->backend() == QRhi::Metal
            ? static_cast<CAMetalLayer *>(chain->proxyData().reserved[0]) : nil;
        if (!layer) {
            publish(request, contentHeadroom, {});
            return;
        }
        using Format = QRhiSwapChain::Format;
        auto rebuild = [this, chain](Format format) {
            auto *priv = QQuickWindowPrivate::get(window);
            const auto proxy = chain->proxyData();
            chain->destroy();
            chain->setProxyData(proxy);
            chain->setFormat(format);
            auto *oldPass = priv->rpDescForSwapchain;
            priv->rpDescForSwapchain = chain->newCompatibleRenderPassDescriptor();
            chain->setRenderPassDescriptor(priv->rpDescForSwapchain);
            delete oldPass;
            return chain->createOrResize();
        };

        constexpr auto hdr = Format::HDRExtendedDisplayP3Linear;
        if (requested == renderedProfile && (!requested || (chain->format() == hdr
                && hasHdrLayerConfiguration(layer, *requested, contentHeadroom)))) {
            publish(request, contentHeadroom, requested);
            return;
        }

        // QRhi changes the drawable format on the scene graph thread. Publish
        // the format and its EDR tags together before presenting the first
        // drawable. Qt's threaded loop can go idle without a Cocoa run-loop
        // commit, leaving WindowServer compositing the photo as SDR.
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        const bool floatOutput = requested
            && ((chain->format() == hdr && layer.pixelFormat == MTLPixelFormatRGBA16Float) || rebuild(hdr));
        if (floatOutput) {
            if (!equalSpace(layer.colorspace, requested->extended))
                layer.colorspace = requested->extended;
            if (!layer.wantsExtendedDynamicRangeContent)
                layer.wantsExtendedDynamicRangeContent = YES;
            if (@available(macOS 15.0, *)) {
                if (![layer.toneMapMode isEqualToString:CAToneMapModeNever])
                    layer.toneMapMode = CAToneMapModeNever;
            }
            if (@available(macOS 26.0, *)) {
                // Metal drawables have no CGImage headroom tag. Let the
                // compositor reserve brightness for the visible photo.
                if (layer.contentsHeadroom != contentHeadroom)
                    layer.contentsHeadroom = contentHeadroom;
                if (![layer.preferredDynamicRange isEqualToString:CADynamicRangeHigh])
                    layer.preferredDynamicRange = CADynamicRangeHigh;
            }
        }
        if ((requested && (!floatOutput || !hasHdrLayerConfiguration(layer, *requested, contentHeadroom)))
                || (!requested && renderedProfile)) {
            requested.reset();
            if (chain->format() != Format::SDR)
                rebuild(Format::SDR);
            if (sdrProfile)
                layer.colorspace = sdrProfile;
            else if (renderedProfile)
                layer.colorspace = renderedProfile->base;
            if (@available(macOS 26.0, *)) {
                layer.preferredDynamicRange = CADynamicRangeStandard;
                layer.contentsHeadroom = 0;
            }
            if (@available(macOS 15.0, *))
                layer.toneMapMode = CAToneMapModeAutomatic;
            layer.wantsExtendedDynamicRangeContent = NO;
        }
        [CATransaction commit];
        if (!NSThread.isMainThread)
            [CATransaction flush];

        const bool formatChanged = renderedProfile != requested;
        renderedProfile = requested;
        publish(request, contentHeadroom, requested);
        if (!formatChanged)
            return;
        if (qEnvironmentVariableIsSet("F4_VIEWER_RESAMPLE_DEBUG"))
            qInfo() << "HDR photo window output" << chain->format()
                    << layer.pixelFormat << bool(layer.wantsExtendedDynamicRangeContent);
        QMetaObject::invokeMethod(window, &QQuickWindow::update, Qt::QueuedConnection);
    }

    QHash<MacHdrImage *, float> clients;
    id screenObserver = nil;
    QMutex mutex;
    bool configurationFailed = false;
    std::shared_ptr<OutputProfile> pending;
    float pendingContentHeadroom = 1;
    QCFType<CGColorSpaceRef> sdrColorSpace;
    std::shared_ptr<OutputProfile> confirmed;
    float confirmedContentHeadroom = 1;
    std::shared_ptr<OutputProfile> profile;
    NSWindow *taggedWindow = nil;
    NSColorSpace *originalProfile = nil;
};

struct PhotoTexture {
    ~PhotoTexture() { [texture release]; }
    id<MTLTexture> texture = nil;
    std::shared_ptr<OutputProfile> profile;
    QSize size;
    QRect region;
};

std::shared_ptr<PhotoTexture> renderPhoto(const HdrImage &photo, id<MTLDevice> device,
                                         const std::shared_ptr<OutputProfile> &profile,
                                         QSize size, QRect region, bool background = false)
{
    @autoreleasepool {
        auto *image = photo.input();
        if (photo.orientation >= 2 && photo.orientation <= 8)
            image = [image imageByApplyingOrientation:photo.orientation];
        const CGRect extent = image.extent;
        if (CGRectIsEmpty(extent))
            return {};

        if (region.isValid()) {
            // The gallery expresses the crop from the top left. Core Image
            // evaluates its region of interest from the bottom left.
            const CGRect crop = CGRectMake(extent.origin.x + region.x(),
                CGRectGetMaxY(extent) - region.y() - region.height(),
                region.width(), region.height());
            image = [[image imageByCroppingToRect:crop] imageByApplyingTransform:
                CGAffineTransformMakeTranslation(-crop.origin.x, -crop.origin.y)];
        } else {
            image = [[image imageByApplyingTransform:CGAffineTransformMakeTranslation(
                -extent.origin.x, -extent.origin.y)]
                imageByApplyingFilter:@"CILanczosScaleTransform" withInputParameters:@{
                    kCIInputScaleKey: @(size.height() / extent.size.height),
                    kCIInputAspectRatioKey: @((size.width() / extent.size.width)
                                             / (size.height() / extent.size.height))}];
        }

        if (!image)
            return {};
        auto result = std::make_shared<PhotoTexture>();
        result->profile = profile;
        result->size = size;
        result->region = region;
        auto *descriptor = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
            width:size.width() height:size.height() mipmapped:NO];
        descriptor.storageMode = MTLStorageModePrivate;
        descriptor.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget;
        result->texture = [device newTextureWithDescriptor:descriptor];
        if (!result->texture)
            return {};
        // The foreground and low-priority prefetch workers each reuse their own
        // command queue. A slow AVIF render cannot block a new foreground job.
        struct WorkerContext {
            ~WorkerContext() { [context release]; [device release]; }
            CIContext *context = nil;
            id<MTLDevice> device = nil;
        };
        static thread_local WorkerContext worker;
        if (device != worker.device) {
            [worker.context release];
            [worker.device release];
            worker.device = [device retain];
            auto queue = [device newCommandQueue];
            worker.context = [[CIContext contextWithMTLCommandQueue:queue options:@{
                kCIContextCacheIntermediates: @NO, kCIContextPriorityRequestLow: @(background)}] retain];
            [queue release];
        }
        auto *destination = [[[CIRenderDestination alloc] initWithMTLTexture:result->texture
                                                                      commandBuffer:nil] autorelease];
        destination.colorSpace = profile->linear;
        destination.flipped = YES;
        auto *task = [worker.context startTaskToRender:image fromRect:CGRectMake(0, 0, size.width(), size.height())
                              toDestination:destination atPoint:CGPointZero error:nil];
        return [task waitUntilCompletedAndReturnError:nil] ? result : nullptr;
    }
}

struct PhotoSource {
    QString key;
    QString path;
    ImageSourceDescriptor descriptor;
    QSharedPointer<ImageSourceProvider> provider;
    QSize catalogSize;
    bool operator==(const PhotoSource &other) const { return key == other.key && catalogSize == other.catalogSize; }
};

PhotoSource gallerySource(GallerySession *gallery, int row, const QString &revision)
{
    if (!gallery || row < 0)
        return {};
    PhotoSource source;
    source.descriptor = gallery->imageSourceDescriptorAt(row);
    source.path = gallery->localPathAt(row);
    source.catalogSize = gallery->imageOriginalSizeAt(row);
    if (source.descriptor.isValid() && source.descriptor.storageClass != QStringLiteral("local"))
        source.provider = gallery->imageSourceProvider();
    if (source.path.isEmpty() && !source.provider)
        return {};
    const QString version = gallery->imageSourceRevisionAt(row);
    source.key = gallery->sessionId() + QChar(0x1f)
        + (source.descriptor.isValid() ? source.descriptor.accessKey() : source.path)
        + QChar(0x1f) + (version.isEmpty() ? revision : version);
    return source;
}

struct PhotoInfo {
    QString format;
    QSize size;
    float headroom = 1;
    bool opaque = false;
    std::weak_ptr<HdrImage> original;
    QHash<QSize, qint64> allocations;
};

PhotoInfo describe(const std::shared_ptr<HdrImage> &photo)
{
    if (!photo->valid())
        return {};
    QSize size;
    if (photo->image)
        size = QSize(int(CGImageGetWidth(photo->image)), int(CGImageGetHeight(photo->image)));
    else {
        const auto extent = photo->input().extent.size;
        size = QSize(int(extent.width), int(extent.height));
    }
    if (photo->orientation >= 5 && photo->orientation <= 8)
        size.transpose();
    const float headroom = std::isfinite(photo->headroom) ? std::clamp(photo->headroom, 1.f, 16.f) : 1.f;
    return {photo->format, size, headroom, photo->isOpaque(), photo};
}

struct FitTarget {
    QSizeF bounds;
    std::shared_ptr<OutputProfile> profile;
    QCFType<CFTypeRef> device;
    bool fitInside = true;
    bool valid() const { return !bounds.isEmpty() && profile && device; }
    id<MTLDevice> metal() const { return (id<MTLDevice>)static_cast<CFTypeRef>(device); }
    qreal scale(const QSize &source) const {
        const qreal x = bounds.width() / source.width(), y = bounds.height() / source.height();
        const qreal fit = fitInside ? std::min(x, y) : std::max(x, y);
        // Neighboring window sizes share a quarter-stop Fit tier.
        return std::clamp(std::exp2(std::ceil(std::log2(std::max(fit, 0.001)) * 4) / 4), 0.001, 1.0);
    }
    QSize size(const QSize &source) const {
        const qreal factor = scale(source);
        return {qMax(1, qCeil(source.width() * factor)), qMax(1, qCeil(source.height() * factor))};
    }
    bool matches(const std::shared_ptr<PhotoTexture> &fit, const QSize &pixels) const {
        return valid() && !pixels.isEmpty() && fit && fit->profile == profile
            && fit->texture.device == metal() && fit->size == size(pixels);
    }
    bool operator==(const FitTarget &other) const {
        return bounds == other.bounds && profile == other.profile && metal() == other.metal()
            && fitInside == other.fitInside;
    }
};

// GUI-thread scheduling and ownership. The immutable source is decoded once
// per in-flight request, and a completed neighbor retains only its Fit texture
// and classification. Original pixels are reacquired on demand for zoom.
class PhotoFitCache final : public QObject
{
    Q_OBJECT
public:
    static PhotoFitCache *get(QObject *parent)
    {
        const QString name = QStringLiteral("zoinPhotoFitCache");
        if (auto *cache = parent->findChild<PhotoFitCache *>(name, Qt::FindDirectChildrenOnly))
            return cache;
        auto *cache = new PhotoFitCache(parent);
        cache->setObjectName(name);
        return cache;
    }

    ~PhotoFitCache() override {
        for (const auto &job : std::as_const(jobs))
            job->cancel->cancel();
    }

    const PhotoInfo *info(const QString &key) const { return metadata.object(key); }

    std::shared_ptr<PhotoTexture> find(const QString &key, const FitTarget &target) const
    {
        const auto *meta = info(key);
        if (meta && target.valid()) {
            for (const auto &entry : fits)
                if (entry.key == key && target.matches(entry.fit, meta->size))
                    return entry.fit;
        }
        return {};
    }

    struct Demand {
        PhotoSource source;
        FitTarget target;
        bool needOriginal = false;
        bool hasFit = false;
        bool failed = false;
        qint64 budget = 0;
    };

    void select(MacHdrImage *owner, Demand demand)
    {
        auto it = selected.find(owner);
        if (demand.source.key.isEmpty()) {
            if (it == selected.end()) return;
            selected.erase(it);
        } else {
            if (it != selected.end() && it->source == demand.source && it->target == demand.target) {
                demand.failed = it->failed;
                if (it->hasFit == demand.hasFit && it->needOriginal == demand.needOriginal
                        && it->budget == demand.budget)
                    return;
            }
            selected.insert(owner, std::move(demand));
        }
        schedule();
    }

    bool failed(MacHdrImage *owner) const {
        const auto it = selected.constFind(owner);
        return it != selected.cend() && it->failed;
    }

    void plan(MacHdrImage *owner, const QList<PhotoSource> &sources, const FitTarget &target, qint64 budget)
    {
        auto it = plans.find(owner);
        if (sources.isEmpty() || !target.valid() || budget <= 0) {
            if (it == plans.end()) return;
            plans.erase(it);
        } else {
            if (it != plans.end() && it->sources == sources && it->target == target && it->budget == budget)
                return;
            plans.insert(owner, {sources, target, budget, {}});
        }
        schedule();
    }

    void release(MacHdrImage *owner) {
        selected.remove(owner);
        plans.remove(owner);
        schedule();
    }

signals:
    void classified(const QString &sourceKey);
    void prepared(const QString &sourceKey);

private:
    explicit PhotoFitCache(QObject *parent) : QObject(parent), metadata(512) {}
    struct Plan { QList<PhotoSource> sources; FitTarget target; qint64 budget; QSet<QString> failed; };
    struct Fit { QString key; std::shared_ptr<PhotoTexture> fit; qint64 bytes; };
    struct Job {
        Demand demand;
        bool background = false;
        QSharedPointer<ImageSourceCancellation> cancel = QSharedPointer<ImageSourceCancellation>::create();
        std::shared_ptr<HdrImage> photo;
    };
    QCache<QString, PhotoInfo> metadata;
    QList<Fit> fits;
    QHash<MacHdrImage *, Demand> selected;
    QHash<MacHdrImage *, Plan> plans;
    QHash<QString, std::shared_ptr<Job>> jobs;
    bool scheduled = false;

    void schedule() {
        if (scheduled) return;
        scheduled = true;
        QMetaObject::invokeMethod(this, [this] { scheduled = false; pump(); }, Qt::QueuedConnection);
    }

    bool wanted(const QString &key) const {
        for (const auto &d : selected)
            if (d.source.key == key) return true;
        for (const auto &p : plans)
            for (const auto &s : p.sources)
                if (s.key == key) return true;
        return false;
    }

    qint64 capacity() const {
        qint64 budget = 0;
        for (const auto &p : std::as_const(plans)) budget = qMax(budget, p.budget);
        for (const auto &d : std::as_const(selected)) budget = qMax(budget, d.budget);
        // Older standalone sessions expose an unlimited CPU Fit cache.
        // Keep the additional VRAM cache bounded on those sessions too.
        return budget == std::numeric_limits<qint64>::max() ? 256 * 1024 * 1024 : budget;
    }

    QList<Demand> admitted() const {
        QList<Demand> result;
        qint64 remaining = capacity();
        auto reserve = [&](const Demand &d, qint64 &allowance) {
            if (!d.target.valid() || remaining <= 0) return;
            const auto *meta = info(d.source.key);
            if (meta && meta->format.isEmpty()) return;
            const QSize pixels = meta ? meta->size : d.source.catalogSize;
            const QSize size = pixels.isEmpty() ? d.target.bounds.toSize() : d.target.size(pixels);
            for (const auto &existing : std::as_const(result)) {
                if (existing.source.key == d.source.key && existing.target.profile == d.target.profile
                        && existing.target.metal() == d.target.metal()
                        && (existing.target == d.target || (!pixels.isEmpty() && existing.target.size(pixels) == size)))
                    return;
            }
            auto fit = find(d.source.key, d.target);
            const qint64 estimated = qMax(qint64(size.width()) * size.height() * 8,
                                          meta ? meta->allocations.value(size) : 0);
            const qint64 bytes = qMax(estimated,
                                      fit ? qint64(fit->texture.allocatedSize) : 0);
            if (bytes > remaining || bytes > allowance) return;
            remaining -= bytes;
            allowance -= bytes;
            result.append(d);
        };
        for (const auto &d : selected) {
            qint64 allowance = d.budget;
            reserve(d, allowance);
        }
        for (const auto &p : plans) {
            qint64 allowance = p.budget;
            for (const auto &source : p.sources)
                if (!p.failed.contains(source.key))
                    reserve({source, p.target}, allowance);
        }
        return result;
    }

    void trim() {
        qint64 total = 0;
        for (const auto &entry : std::as_const(fits)) total += entry.bytes;
        const auto budget = capacity();
        if (total <= budget) return;
        const auto keep = admitted();
        // Drop previous plans first, preserving the current and nearest
        // neighbors. Their order comes from the common viewer Fit plan.
        for (qsizetype i = fits.size(); total > budget && i > 0;) {
            --i;
            const auto &entry = fits.at(i);
            const auto *meta = info(entry.key);
            const bool retained = meta && std::any_of(keep.cbegin(), keep.cend(), [&](const Demand &d) {
                return d.source.key == entry.key && d.target.matches(entry.fit, meta->size);
            });
            if (!retained)
                total -= fits.takeAt(i).bytes;
        }
    }

    bool needsWork(const Demand &d) const {
        const auto *meta = info(d.source.key);
        if (d.failed) return false;
        if (!meta) return true;
        if (meta->format.isEmpty()) return false;
        return (d.needOriginal && meta->original.expired())
            || (d.target.valid() && !d.hasFit && !find(d.source.key, d.target));
    }

    void pump() {
        trim();
        bool backgroundBusy = false;
        for (const auto &job : std::as_const(jobs)) {
            backgroundBusy |= job->background;
            if (!wanted(job->demand.source.key))
                job->cancel->cancel();
        }
        bool foregroundBusy = false;
        for (const auto &d : std::as_const(selected)) {
            if (!needsWork(d)) continue;
            foregroundBusy = true;
            if (!jobs.contains(d.source.key)) start(d, false);
        }
        if (foregroundBusy || backgroundBusy) return;
        for (const auto &d : admitted()) {
            if (!jobs.contains(d.source.key) && needsWork(d)) {
                start(d, true);
                return;
            }
        }
    }

    void start(const Demand &demand, bool background) {
        auto job = std::make_shared<Job>();
        job->demand = demand;
        job->background = background;
        jobs.insert(demand.source.key, job);
        if (auto *meta = info(demand.source.key))
            job->photo = meta->original.lock();
        if (job->photo) {
            // Defer the next stage so a synchronous client notification cannot
            // mutate the selection while pump() is iterating its demands.
            QMetaObject::invokeMethod(this, [this, job] { render(job); }, Qt::QueuedConnection);
            return;
        }
        auto *watcher = new QFutureWatcher<HdrImage>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, job] {
            job->photo = std::make_shared<HdrImage>(watcher->result());
            watcher->deleteLater();
            const QString key = job->demand.source.key;
            if (job->cancel->isCanceled()) { finish(job, false); return; }
            if (!job->photo->valid() && !job->photo->knownSdr) { finish(job, true); return; }
            auto meta = describe(job->photo);
            if (const auto *prior = info(key))
                meta.allocations = prior->allocations;
            metadata.insert(key, new PhotoInfo(std::move(meta)));
            emit classified(key);
            if (!job->photo->valid()) { finish(job, false); return; }
            render(job);
        });
        watcher->setFuture(QtConcurrent::run(photoPool(background), [source = demand.source, cancel = job->cancel] {
            if (cancel->isCanceled()) return HdrImage{};
            auto lease = source.provider ? source.provider->materialize(source.descriptor, cancel) : nullptr;
            if (cancel->isCanceled() || (source.provider && !lease)) return HdrImage{};
            const auto path = lease ? lease->localPath() : source.path;
            return decode(path, std::move(lease));
        }));
    }

    void render(const std::shared_ptr<Job> &job) {
        const auto key = job->demand.source.key;
        if (job->cancel->isCanceled() || !wanted(key)) { finish(job, false); return; }
        FitTarget target;
        for (const auto &d : std::as_const(selected)) {
            if (d.source.key == key && !d.failed && !d.hasFit && d.target.valid() && !find(key, d.target)) {
                target = d.target;
                if (target == job->demand.target) break;
            }
        }
        const bool background = !target.valid();
        if (background) {
            for (const auto &d : admitted()) {
                if (d.source.key == key && !d.failed && !d.hasFit && !find(key, d.target)) {
                    target = d.target;
                    break;
                }
            }
        }
        if (!target.valid()) { finish(job, false); return; }
        const auto size = target.size(info(key)->size);
        job->demand.target = target;
        job->background = background;
        auto *watcher = new QFutureWatcher<std::shared_ptr<PhotoTexture>>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, job, key] {
            const auto fit = watcher->result();
            watcher->deleteLater();
            if (fit && !job->cancel->isCanceled() && wanted(key)) {
                const qint64 bytes = qMax(qint64(fit->texture.allocatedSize),
                                          qint64(fit->size.width()) * fit->size.height() * 8);
                if (auto *meta = metadata.object(key))
                    meta->allocations[fit->size] = qMax(meta->allocations.value(fit->size), bytes);
                fits.prepend({key, fit, bytes});
            }
            finish(job, !fit && !job->cancel->isCanceled());
        });
        watcher->setFuture(QtConcurrent::run(photoPool(background, true),
            [photo = job->photo, target, size, cancel = job->cancel, background] {
                if (cancel->isCanceled()) return std::shared_ptr<PhotoTexture>{};
                return renderPhoto(*photo, target.metal(), target.profile, size, {}, background);
            }));
    }

    void finish(const std::shared_ptr<Job> &job, bool failed) {
        const auto key = job->demand.source.key;
        if (failed) {
            for (auto &p : plans)
                if (p.target == job->demand.target) p.failed.insert(key);
            for (auto &d : selected)
                if (d.source.key == key && (!job->photo || !job->photo->valid() || d.target == job->demand.target))
                    d.failed = true;
        }
        jobs.remove(key);
        emit prepared(key);
        trim();
        schedule();
    }
};

class PhotoTextureNode final : public QSGTextureProvider, public QSGNode
{
public:
    enum class Import { Unchanged, Updated, Failed };

    explicit PhotoTextureNode(QQuickWindow *window)
    {
        // QRhi Metal records without retaining foreign Metal resources.
        // The presentation may replace the current texture while the GPU
        // is still using it in a previously submitted frame.
        connect(window, &QQuickWindow::beforeRendering, this, [this, window] {
            if (!source || !wrapper || !window->swapChain())
                return;
            auto *buffer = window->swapChain()->currentFrameCommandBuffer();
            const auto *native = static_cast<const QRhiMetalCommandBufferNativeHandles *>(
                buffer->nativeHandles());
            auto *commandBuffer = (id<MTLCommandBuffer>)native->commandBuffer;
            auto used = source;
            [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) { (void)used; }];
        }, Qt::DirectConnection);
    }

    QSGTexture *texture() const override { return wrapper.get(); }

    Import setSource(QQuickWindow *window, const std::shared_ptr<PhotoTexture> &next)
    {
        if (source == next)
            return Import::Unchanged;
        wrapper.reset();
        source = next;
        if (source) {
            auto *rhi = window->rhi();
            auto texture = std::unique_ptr<QRhiTexture>(rhi->newTexture(QRhiTexture::RGBA16F, source->size));
            if (texture->createFrom({quint64(source->texture), 0})) {
                wrapper.reset(window->createTextureFromRhiTexture(
                    texture.get(), QQuickWindow::TextureHasAlphaChannel));
                if (wrapper)
                    texture.release();
            }
        }
        const auto result = source && !wrapper ? Import::Failed : Import::Updated;
        emit textureChanged();
        return result;
    }

private:
    std::shared_ptr<PhotoTexture> source;
    std::unique_ptr<QSGTexture> wrapper;
};
class PhotoDetailItem final : public QQuickItem
{
public:
    explicit PhotoDetailItem(QQuickItem *parent) : QQuickItem(parent)
    {
        setFlag(ItemHasContents);
        setSize(QSizeF(1, 1));
    }

    void setSource(std::shared_ptr<PhotoTexture> texture)
    {
        source = std::move(texture);
        update();
    }

    bool isTextureProvider() const override { return true; }

    QSGTextureProvider *textureProvider() const override
    {
        if (!window() || !window()->rhi())
            return nullptr;
        if (!node)
            node = new PhotoTextureNode(window());
        node->setSource(window(), source);
        return node;
    }

protected:
    QSGNode *updatePaintNode(QSGNode *, UpdatePaintNodeData *) override
    {
        return static_cast<PhotoTextureNode *>(textureProvider());
    }

private:
    std::shared_ptr<PhotoTexture> source;
    mutable QPointer<PhotoTextureNode> node;
};
} // namespace

class MacHdrImage::Presentation
{
public:
    PhotoSource source;
    std::shared_ptr<HdrImage> content;
    QPointer<PhotoFitCache> cache;
    QList<PhotoSource> neighbors;
    qint64 budget = 0;
    qint64 planBudget = 0;
    QPointer<GallerySession> planSession;
    QMetaObject::Connection planSessionGone;
    std::shared_ptr<PhotoTexture> texture;
    QPointer<PhotoTextureNode> node;
    PhotoDetailItem *detailItem = nullptr;
    QRect requestedRegion;
    QPointer<WindowOutput> output;
    QPointer<QQuickWindow> observedWindow;
    QTimer poll;
    QMetaObject::Connection outputChanged;
    QMetaObject::Connection viewportWidthChanged, viewportHeightChanged;
    bool preparingDetail = false;
    bool baseTextureFailed = false;
    QSize requestedSize;
    std::shared_ptr<OutputProfile> requestedProfile;
    id<MTLDevice> requestedDevice = nil;
};

const MacHdrImage::TransferCurve *MacHdrImage::transferCurve(QQuickWindow *window)
{
    const auto *output = WindowOutput::get(window);
    return output && output->renderedProfile ? &output->renderedProfile->curve : nullptr;
}

QQuickItem *MacHdrImage::detailSource() const { return m_presentation->detailItem; }

bool MacHdrImage::isTextureProvider() const { return true; }

QSGTextureProvider *MacHdrImage::textureProvider() const
{
    if (!window() || !window()->rhi())
        return nullptr;
    if (!m_presentation->node)
        m_presentation->node = new PhotoTextureNode(window());
    if (m_presentation->node->setSource(window(), m_presentation->texture) == PhotoTextureNode::Import::Failed) {
        auto *item = const_cast<MacHdrImage *>(this);
        const auto failed = m_presentation->texture;
        QMetaObject::invokeMethod(item, [item, failed] {
            auto &state = *item->m_presentation;
            if (state.texture != failed)
                return;
            // A resized, recolored or moved item may already be preparing a
            // replacement. Only stop retrying the exact Fit import that failed.
            state.baseTextureFailed = state.requestedProfile == failed->profile
                && state.requestedDevice == failed->texture.device && state.requestedSize == failed->size;
            state.texture.reset();
            item->m_textureSize = {};
            item->update();
            emit item->textureSizeChanged();
            item->synchronizeLayer();
        }, Qt::QueuedConnection);
    }
    return m_presentation->node;
}

QSGNode *MacHdrImage::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    if (old && m_presentation->node != old)
        delete old;
    return static_cast<PhotoTextureNode *>(textureProvider());
}

MacHdrImage::MacHdrImage(QQuickItem *parent)
    : QQuickItem(parent), m_presentation(std::make_unique<Presentation>())
{
    setFlag(ItemHasContents);
    m_presentation->detailItem = new PhotoDetailItem(this);
    m_presentation->poll.setInterval(160);
    connect(&m_presentation->poll, &QTimer::timeout, this, &MacHdrImage::synchronizeLayer);
    auto trackWindow = [this](QQuickWindow *window) {
        disconnect(m_windowFrame);
        disconnect(m_presentation->outputChanged);
        if (m_presentation->observedWindow)
            m_presentation->observedWindow->removeEventFilter(this);
        m_presentation->observedWindow = window;
        if (m_presentation->output)
            m_presentation->output->refresh(this, 0.f, false);
        m_presentation->output = nullptr;
        if (m_presentation->cache) {
            disconnect(m_presentation->cache, nullptr, this, nullptr);
            m_presentation->cache->release(this);
        }
        auto *cache = PhotoFitCache::get(window ? static_cast<QObject *>(window) : qApp);
        m_presentation->cache = cache;
        auto wake = [this](const QString &key) {
            if (m_sourceKey == key)
                synchronizeLayer();
        };
        connect(cache, &PhotoFitCache::classified, this, wake);
        connect(cache, &PhotoFitCache::prepared, this, wake);
        if (window) {
            window->installEventFilter(this);
            m_windowFrame = connect(window, &QWindow::screenChanged, this, &MacHdrImage::synchronizeLayer);
        }
        synchronizeLayer();
    };
    connect(this, &QQuickItem::windowChanged, this, trackWindow);
    trackWindow(window());
    connect(this, &QQuickItem::visibleChanged, this, &MacHdrImage::synchronizeLayer);
    connect(this, &MacHdrImage::viewingChanged, this, &MacHdrImage::synchronizeLayer);
    connect(this, &MacHdrImage::detailEnabledChanged, this, &MacHdrImage::synchronizeLayer);
    connect(this, &QQuickItem::widthChanged, this, &MacHdrImage::synchronizeLayer);
    connect(this, &QQuickItem::heightChanged, this, &MacHdrImage::synchronizeLayer);
    connect(this, &MacHdrImage::viewingViewportChanged, this, [this] {
        auto &state = *m_presentation;
        disconnect(state.viewportWidthChanged);
        disconnect(state.viewportHeightChanged);
        if (auto *viewport = viewingViewport()) {
            state.viewportWidthChanged = connect(viewport, &QQuickItem::widthChanged, this, &MacHdrImage::synchronizeLayer);
            state.viewportHeightChanged = connect(viewport, &QQuickItem::heightChanged, this, &MacHdrImage::synchronizeLayer);
        }
        synchronizeLayer();
    });
}

MacHdrImage::~MacHdrImage()
{
    disconnect(this, nullptr, this, nullptr);
    disconnect(m_windowFrame);
    disconnect(m_presentation->outputChanged);
    disconnect(m_presentation->viewportWidthChanged);
    disconnect(m_presentation->viewportHeightChanged);
    if (m_presentation->observedWindow)
        m_presentation->observedWindow->removeEventFilter(this);
    if (m_presentation->output)
        m_presentation->output->refresh(this, 0.f, false);
    if (m_presentation->cache)
        m_presentation->cache->release(this);
    if (m_cancellation)
        m_cancellation->cancel();
}

bool MacHdrImage::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_presentation->observedWindow
            && (event->type() == QEvent::Expose || event->type() == QEvent::DevicePixelRatioChange))
        QMetaObject::invokeMethod(this, &MacHdrImage::synchronizeLayer, Qt::QueuedConnection);
    return QQuickItem::eventFilter(watched, event);
}

void MacHdrImage::setPath(const QString &path)
{
    m_presentation->budget = 0;
    load(path, path, {}, {});
}

void MacHdrImage::setGalleryEntry(QObject *session, int index, const QString &revision)
{
    auto *gallery = qobject_cast<GallerySession *>(session);
    auto source = gallerySource(gallery, index, revision);
    m_presentation->budget = gallery ? gallery->viewerFitByteBudget() : 0;
    load(std::move(source.key), std::move(source.path), std::move(source.descriptor),
         std::move(source.provider), source.catalogSize);
}

void MacHdrImage::setFitPrefetch(QObject *session, const QList<int> &rows, const QString &revision)
{
    auto &state = *m_presentation;
    auto *gallery = qobject_cast<GallerySession *>(session);
    if (state.planSession != gallery) {
        disconnect(state.planSessionGone);
        state.planSession = gallery;
        if (gallery)
            state.planSessionGone = connect(gallery, &QObject::destroyed, this, [this] { setFitPrefetch(nullptr, {}, {}); });
    }
    state.planBudget = gallery ? gallery->viewerFitByteBudget() : 0;
    state.neighbors.clear();
    if (gallery && state.planBudget > 0) {
        for (int row : rows) {
            auto source = gallerySource(gallery, row, revision);
            if (!source.key.isEmpty())
                state.neighbors.append(std::move(source));
        }
    }
    synchronizeLayer();
}

void MacHdrImage::load(QString key, QString path, ImageSourceDescriptor descriptor,
                       QSharedPointer<ImageSourceProvider> provider, QSize catalogSize)
{
    if (m_sourceKey == key)
        return;
    m_sourceKey = key;
    auto &state = *m_presentation;
    if (m_cancellation)
        m_cancellation->cancel();
    m_cancellation = key.isEmpty() ? QSharedPointer<ImageSourceCancellation>{}
                                   : QSharedPointer<ImageSourceCancellation>::create();
    state.source = {std::move(key), std::move(path), std::move(descriptor), std::move(provider), catalogSize};
    state.content.reset();
    state.texture.reset();
    state.baseTextureFailed = false;
    state.requestedSize = {};
    state.requestedRegion = {};
    state.detailItem->setSource({});
    const bool hadDetail = !m_detailRect.isEmpty();
    const bool hadTexture = !m_textureSize.isEmpty();
    m_detailRect = {};
    m_detailSize = {};
    m_textureSize = {};
    synchronizeLayer();
    if (hadDetail && m_detailRect.isEmpty())
        emit detailChanged();
    if (hadTexture && m_textureSize.isEmpty())
        emit textureSizeChanged();
    update();
}

void MacHdrImage::synchronizeLayer()
{
    auto &state = *m_presentation;
    if (!state.cache) return;
    const QString key = m_sourceKey;
    const bool hasSource = !key.isEmpty();
    const bool capable = (hasSource || !state.neighbors.isEmpty()) && hdrCapableWindow(this);
    const bool exposed = capable && window()->isExposed();
    const bool usable = exposed && viewing() && hasSource;
    // A fixed plan owner can be idle while the alternate slot is on screen.
    if (!state.output && (viewing() && hasSource || !state.neighbors.isEmpty()) && exposedMetalWindow(this)) {
        state.output = WindowOutput::get(window());
        if (!state.output)
            state.output = new WindowOutput(window());
        state.outputChanged = connect(state.output, &WindowOutput::outputChanged,
                                      this, &MacHdrImage::synchronizeLayer, Qt::QueuedConnection);
    }
    FitTarget target;
    if (state.output && exposed && (usable || !state.neighbors.isEmpty())) {
        target.profile = state.output->textureProfile();
        target.device = QCFType<CFTypeRef>::constructFromGet((CFTypeRef)state.output->device);
        const auto *viewport = viewingViewport();
        target.bounds = (viewport ? viewport->size() : size()) * window()->effectiveDevicePixelRatio();
        target.fitInside = viewport != nullptr;
    }
    state.cache->plan(this, state.neighbors, target, state.planBudget);

    const auto *meta = hasSource ? state.cache->info(key) : nullptr;
    const PhotoInfo info = meta ? *meta : PhotoInfo{};
    if (!state.content && viewing())
        state.content = info.original.lock();
    const bool hdr = !info.format.isEmpty();
    if (m_hdrFormat != info.format || m_pixelSize != info.size || m_contentHeadroom != info.headroom) {
        m_hdrFormat = info.format;
        m_pixelSize = info.size;
        m_contentHeadroom = info.headroom;
        emit hdrFormatChanged();
        if (key != m_sourceKey) return;
    }
    if (state.output) {
        const float needed = info.headroom > 1.f ? info.headroom : 2.f;
        state.output->refresh(this, usable && hdr ? needed : 0.f, usable);
    }
    if (exposed && (usable || !state.neighbors.isEmpty()) && state.output) {
        if (!state.poll.isActive()) state.poll.start();
    } else {
        state.poll.stop();
    }
    const auto confirmed = usable && state.output ? state.output->readyProfile() : nullptr;
    const qreal available = usable && state.output ? state.output->headroom : 1;
    if (!qFuzzyCompare(m_displayHeadroom, available)) {
        m_displayHeadroom = available;
        emit displayHeadroomChanged();
        if (key != m_sourceKey) return;
    }

    const auto wanted = usable ? target : FitTarget{};
    const QSize fitSize = wanted.valid() && hdr ? wanted.size(info.size) : QSize{};
    if (state.requestedSize != fitSize || state.requestedProfile != wanted.profile
            || state.requestedDevice != wanted.metal()) {
        state.baseTextureFailed = false;
        state.requestedSize = fitSize;
        state.requestedProfile = wanted.profile;
        state.requestedDevice = wanted.metal();
        state.requestedRegion = {};
    }
    if (!state.baseTextureFailed && !wanted.matches(state.texture, info.size)) {
        if (auto fit = state.cache->find(key, wanted)) {
            state.texture = std::move(fit);
            m_textureSize = state.texture->size;
            if (qEnvironmentVariableIsSet("F4_VIEWER_RESAMPLE_DEBUG"))
                qInfo() << "HDR photo texture ready" << m_hdrFormat << m_textureSize;
            emit textureSizeChanged();
            if (key != m_sourceKey) return;
            update();
        }
    }
    const bool exactFit = wanted.matches(state.texture, info.size);
    const bool ready = confirmed && state.texture && state.texture->profile == confirmed
        && state.texture->texture.device == state.output->device;
    QRect detail;
    const auto *viewport = viewingViewport();
    if (detailEnabled() && exactFit && viewport && !size().isEmpty() && info.opaque) {
        const qreal zoom = std::max(width() / info.size.width(), height() / info.size.height())
            * window()->effectiveDevicePixelRatio();
        if (zoom > wanted.scale(info.size) * 1.05) {
            const QRectF visible = mapRectFromItem(viewport, viewport->boundingRect()).intersected(boundingRect());
            const qreal xScale = info.size.width() / width(), yScale = info.size.height() / height();
            const QRect pixels = QRectF(visible.x() * xScale, visible.y() * yScale,
                visible.width() * xScale, visible.height() * yScale).toAlignedRect();
            if (!pixels.isEmpty() && !state.requestedRegion.contains(pixels)) {
                const int dx = pixels.width() / 4, dy = pixels.height() / 4;
                detail = pixels.adjusted(-dx, -dy, dx, dy).intersected(QRect(QPoint(), info.size));
                if (qint64(detail.width()) * detail.height() > 16 * 1024 * 1024)
                    detail = {};
            }
        } else {
            state.requestedRegion = {};
        }
    } else {
        state.requestedRegion = {};
    }
    if (state.requestedRegion.isEmpty() && !m_detailRect.isEmpty()) {
        state.detailItem->setSource({});
        m_detailRect = {};
        m_detailSize = {};
        emit detailChanged();
        if (key != m_sourceKey) return;
    }
    state.cache->select(this, {state.source, wanted, !detail.isEmpty() && !state.content,
                              exactFit || state.baseTextureFailed, false, usable ? state.budget : 0});
    if (!detail.isEmpty() && state.content && !state.preparingDetail)
        prepareDetail(detail);

    const bool failed = state.cache->failed(this);
    const bool active = ready && available > 1.01;
    const bool probing = hasSource && !meta && !failed;
    const bool waitingForFit = confirmed && hdr && wanted.valid() && !exactFit && !state.baseTextureFailed && !failed;
    const bool pending = viewing() && capable && ((!exposed && hdr) || probing
        || (usable && hdr && state.output && (state.output->awaitingProfile() || waitingForFit)));
    setPresentationState(active, !active && pending);
}

void MacHdrImage::prepareDetail(const QRect &region)
{
    auto &state = *m_presentation;
    state.preparingDetail = true;
    state.requestedRegion = region;
    const auto cancellation = m_cancellation;
    const auto profile = state.requestedProfile;
    const auto device = QCFType<CFTypeRef>::constructFromGet((CFTypeRef)state.requestedDevice);
    auto *watcher = new QFutureWatcher<std::shared_ptr<PhotoTexture>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, cancellation, region] {
        auto &state = *m_presentation;
        state.preparingDetail = false;
        auto texture = watcher->result();
        if (texture && !cancellation->isCanceled() && state.requestedRegion == region
                && state.requestedProfile == texture->profile && state.requestedDevice == texture->texture.device) {
            m_detailRect = QRectF(qreal(region.x()) / m_pixelSize.width(), qreal(region.y()) / m_pixelSize.height(),
                                  qreal(region.width()) / m_pixelSize.width(), qreal(region.height()) / m_pixelSize.height());
            m_detailSize = texture->size;
            state.detailItem->setSource(std::move(texture));
            emit detailChanged();
        }
        watcher->deleteLater();
        synchronizeLayer();
    });
    watcher->setFuture(QtConcurrent::run(photoPool(false, true),
        [photo = state.content, device, profile, region, cancellation] {
            if (cancellation->isCanceled()) return std::shared_ptr<PhotoTexture>{};
            return renderPhoto(*photo, (id<MTLDevice>)static_cast<CFTypeRef>(device), profile, region.size(), region);
        }));
}
} // namespace ZoinGallery

#include "MacHdrImage_mac.moc"
