#include "ThumbnailLoader.h"
#include "VectorSource.h"
#include <QSvgRenderer>
#include "Decoders/ImageDecoderInterface.h"
#include "Decoders/PagedImageDocument.h"
#include "Decoders/TextThumbnail.h"
#include "DisplayColorSpace.h"
#include "ViewerResampler.h"
#include "src/embed/DecodeSizePolicy.h"

#include <QDebug>
#include <QImage>
#include <QFile>
#include <QString>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QMimeDatabase>

#include <cassert>
#include <string>

#include <memory>

void ThumbnailLoader::init() {
    // Just to fully instantiate it here
    supportedFormats();
}

bool ThumbnailLoader::readMetadata(ImageInfo &result) {
    const QFileInfo fileInfo(result.path);
    if (!result.lastModified.isValid()) {
        result.lastModified = fileInfo.lastModified();
    }
    if (result.fileSize < 0) {
        result.fileSize = fileInfo.size();
    }

    if (isVectorSource(result)) {
        QSvgRenderer source(result.path);
        result.imageSize = source.isValid() ? source.defaultSize() : QSize{};
        result.orientation = ExifOrientation::Horizontal;
        return source.isValid() && !result.imageSize.isEmpty();
    }
    bool metadataRead = false;
    for (int i = 0; i < ImageDecoderFactory::decoderCount(); i++) {
        const auto decoder = ImageDecoderFactory::createDecoder(i);
        if (decoder && decoder->readMetadata(result)) {
            // Missing EXIF orientation is commonly reported as zero. Its
            // dimensions are unrotated and must remain cacheable.
            if (result.orientation < ExifOrientation::Horizontal
                || result.orientation > ExifOrientation::Rotate270CW) {
                result.orientation = ExifOrientation::Horizontal;
            }
            metadataRead = true;
            break;
        }
    }
    if (!result.exif.contains("Size")) {
        result.exif["Size"] = fileInfo.size();
    }
    if (!result.exif.contains("DateTime")) {
        result.exif["DateTimeCreated"] = fileInfo.birthTime();
    }
    if (ZoinGallery::PagedImageDocument::usesPageThumbnail(result.formatHint())) {
        ZoinGallery::PageError error;
        auto document = ZoinGallery::PagedImageDocument::open(
            result.path, result.formatHint(), error);
        if (!document)
            return false;
        result.imageSize = document->pageSize(0).toSize();
        result.orientation = ExifOrientation::Horizontal;
        return !result.imageSize.isEmpty();
    }
    return metadataRead;
}

bool ThumbnailLoader::readImage(ImageData &result) {
    if (ZoinGallery::PagedImageDocument::usesPageThumbnail(result.request.info.formatHint()))
        return true; // The decoder reads the leased local file on demand.
    bool previewLoaded = false;
    for (int i = 0; i < ImageDecoderFactory::decoderCount(); i++) {
        const auto decoder = ImageDecoderFactory::createDecoder(i);
        previewLoaded = decoder && decoder->readPreviewAndMime(result);
        if (previewLoaded) {
            result.nativeDecodeSupported = decoder->supportsNativeDecode();
            break;
        }
    }
    if (result.mimeType.isEmpty()) {
        result.mimeType = result.request.info.source.mimeType;
    }
    if (result.mimeType.isEmpty()) {
        result.mimeType = QMimeDatabase().mimeTypeForFile(
            result.request.info.formatHint()).name();
        if (isExtensionMatch(result.request.info.formatHint(), {"psd", "psb"})) {
            result.mimeType = "psd";
        } else if (isExtensionMatch(result.request.info.formatHint(), {"dds"})) {
            result.mimeType = "image/vnd.ms-dds";
        } else if (isExtensionMatch(result.request.info.formatHint(), {"webp"})) {
            result.mimeType = "image/webp";
        }
    }

    QSize targetSize = result.request.targetSize;
    if (!result.request.checkCache &&
        result.request.expandToCacheResolution) {
        targetSize = expandToCacheImageResolution(targetSize);
    }
    QSize sizeRotated = rotateToOrientation(result.request.info.imageSize, result.request.info.orientation);
    if (result.data.isNull() &&
        ((result.request.viewerRequest && result.nativeDecodeSupported) || !previewLoaded ||
                          sizeRotated.width() < targetSize.width() ||
                          sizeRotated.height() < targetSize.height())) {
        QFile f(result.request.info.path);
        if (!f.open(QFile::ReadOnly)) {
            return previewLoaded;
        }
        result.data = f.readAll();
        f.close();
    }
    return true;
}

QImage ThumbnailLoader::decode(const ImageData &imageData, DecodedImageInfo &decodedInfo) {
    const auto &info = imageData.request.info;
    if (info.thumbnailKind == QStringLiteral("office")) {
        decodedInfo.decoderUsed = QStringLiteral("office");
        return normalizeToDisplayColorSpace(QImage::fromData(imageData.data, "PNG"));
    }
    if (info.thumbnailKind == QStringLiteral("text")) {
        decodedInfo.decoderUsed = QStringLiteral("text");
        return normalizeToDisplayColorSpace(
            ZoinGallery::TextThumbnail::render(imageData.data, info.formatHint()));
    }
    if (ZoinGallery::PagedImageDocument::usesPageThumbnail(info.formatHint())) {
        ZoinGallery::PageError error;
        auto document = ZoinGallery::PagedImageDocument::open(info.path, info.formatHint(), error);
        if (!document)
            return {};
        const QSize size = ZoinGallery::boundedPageRaster(
            document->pageSize(0), imageData.request.targetSize, document->scalable());
        decodedInfo.decoderUsed = QFileInfo(info.formatHint()).suffix().toUpper();
        return normalizeToDisplayColorSpace(document->render(0, size, {}, [] { return false; }).pixels);
    }
    QSize targetSize = imageData.request.targetSize;
    if (!imageData.request.checkCache &&
        imageData.request.expandToCacheResolution) {
        targetSize = expandToCacheImageResolution(targetSize);
    }
    // A decoder's scaled-IDCT/area shortcut discards frequencies before the
    // viewer's scale-aware filter can process them. Keep the request's tier
    // unchanged for caching, and decode source (or fallback preview) natively.
    if (imageData.request.viewerRequest) {
        targetSize = {};
    }

    const auto orientation = imageData.request.info.orientation;
    const QSize decodeTarget = rotateToOrientation(targetSize, orientation);
    QSize thumbnailBounds;
    if (!imageData.request.viewerRequest) {
        thumbnailBounds = imageData.request.targetSize;
        // A cache write can resize the decoded frame even when it already
        // fits the visible thumbnail.
        if (imageData.request.storeInPersistentCache && !thumbnailBounds.isEmpty()) {
            constexpr int edge = ZoinGallery::MaximumPanelThumbnailEdge;
            const QSize cacheBounds = imageData.request.info.source.isValid()
                ? QSize(edge, edge) : CACHE_IMAGE_RESOLUTION;
            thumbnailBounds = thumbnailBounds.boundedTo(cacheBounds);
        }
        thumbnailBounds = rotateToOrientation(thumbnailBounds, orientation);
    }
    QImage image;
    if (!imageData.data.isNull()) {
        // qDebug() << "ZZ DECODE" << imageData.request.info.path << imageData.mimeType;
        image = decodeImage(imageData.data, imageData.mimeType,
                            decodeTarget, thumbnailBounds, decodedInfo);
    }
    if (image.isNull() && imageData.previewData) {
        // qDebug() << "ZZ DECODE PREVIEW" << imageData.request.info.path << imageData.previewMimeType;
        QByteArray previewData = QByteArray::fromRawData(imageData.previewData.get(), imageData.previewDataSize);
        image = decodeImage(previewData, imageData.previewMimeType,
                            decodeTarget, thumbnailBounds, decodedInfo);
        decodedInfo.previewUsed = "Used preview " + imageData.previewUsed;
        decodedInfo.isAuthoritativePreview = !image.isNull()
            && !imageData.nativeDecodeSupported;
    }
    if (!image.isNull()) {
        image = rotateAndFlip(image, orientation);
    }
    return image;
}

QImage ThumbnailLoader::decodeImage(const QByteArray &data, const QString &mimeType,
                                   QSize decodeTarget, QSize thumbnailBounds,
                                   DecodedImageInfo &decodedInfo) {
    QImage result;
    QElapsedTimer t;
    t.start();
    // qDebug() << "ZZ MIME??" << mimeType;
    for (int i = 0; i < ImageDecoderFactory::decoderCount(); i++) {
        const auto decoder = ImageDecoderFactory::createDecoder(i);
        if (!decoder) {
            continue;
        }
        result = thumbnailBounds.isEmpty() ? decoder->decode(mimeType, data, decodeTarget)
            : decoder->decodeThumbnail(mimeType, data, decodeTarget, thumbnailBounds);
        if (!result.isNull()) {
            decodedInfo.decoderUsed = decoder->decoderName();
            break;
        }
    }
    decodedInfo.decodingTookTime = t.restart();
    return normalizeToDisplayColorSpace(result);
}

QImage ThumbnailLoader::normalizeToDisplayColorSpace(QImage image) {
    return DisplayColorSpace::convertImage(image);
}

QImage ThumbnailLoader::createThumbnail(const QImage &image, QSize dimensions,
                                        Qt::AspectRatioMode aspectMode,
                                        const std::function<bool()> &isCanceled) {
    if (dimensions.width() >= image.width() && dimensions.height() >= image.height()) {
        return image;
    }
    if (image.isNull() || dimensions.isEmpty()) {
        return {};
    }
    const QSize fitted = image.size().scaled(dimensions, aspectMode).expandedTo(QSize(1, 1));
    return ZoinGallery::ViewerResampler::downsample(image, fitted, isCanceled);
}

QImage ThumbnailLoader::createViewerImage(const QImage &image, QSize dimensions) {
    return ZoinGallery::ViewerResampler::downsample(image, dimensions);
}

QImage ThumbnailLoader::rotateAndFlip(const QImage &image, ExifOrientation orientation) {
    if (orientation && orientation != ExifOrientation::Horizontal) {
        QTransform transform;
        if (orientation == ExifOrientation::Rotate270CW) {
            transform.rotate(270);
        }
        else if (orientation == ExifOrientation::Rotate90CW) {
            transform.rotate(90);
        }
        else if (orientation == ExifOrientation::Rotate180) {
            transform.rotate(180);
        }
        else if (orientation == ExifOrientation::MirrorHorizontal) {
            transform.scale(-1, 1);
        }
        else if (orientation == ExifOrientation::MirrorHorizontalAndRotate270CW) {
            transform.rotate(270);
            transform.scale(-1, 1);
        }
        else if (orientation == ExifOrientation::MirrorHorizontalAndRotate90CW) {
            transform.rotate(90);
            transform.scale(-1, 1);
        }
        else if (orientation == ExifOrientation::MirrorVertical) {
            transform.scale(1, -1);
        }
        return image.transformed(transform);
    }
    return image;
}

QStringList ThumbnailLoader::supportedFormats() {
    // Function-local static initialization is serialized by C++. This keeps
    // plugin discovery lazy without allowing two first decode requests to
    // race while publishing the shared extension table.
    static const QStringList formats = [] {
        QSet<QString> formatsSet;
        for (int i = 0; i < ImageDecoderFactory::decoderCount(); i++) {
            const auto decoder = ImageDecoderFactory::createDecoder(i);
            if (!decoder) {
                continue;
            }
            const QStringList supportedFormats = decoder->supportedFormats();
            for (const QString &extension : supportedFormats) {
                formatsSet.insert(QString("*.%1").arg(extension));
            }
        }
        if (ZoinGallery::PagedImageDocument::isPdf(QStringLiteral("file.pdf")))
            formatsSet.insert(QStringLiteral("*.pdf"));
        const QStringList result(formatsSet.begin(), formatsSet.end());
        qDebug() << "All supported formats:" << result;
        return result;
    }();
    return formats;
}

bool ThumbnailLoader::isFormatSupported(const QString &fileName) {
    for (const QString &format : supportedFormats()) {
        if (fileName.endsWith(format.right(format.length() - 1), Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}
