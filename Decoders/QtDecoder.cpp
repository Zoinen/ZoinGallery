#include "QtDecoder.h"
#include "IcnsCodec.h"
#include "ImageFile.h"

#include <QBuffer>
#include <QImageReader>

#if defined(ZOIN_ENABLE_PSD)
#include <QtPlugin>
Q_IMPORT_PLUGIN(PSDPlugin)
#endif

REGISTER_DECODER_DEFINITION(QtDecoder)

// ICO and CUR store alternate sizes of one image, often smallest first.
// Keep the largest raster for the panel cache and leave viewer paging alone.
static void selectLargestIconFrame(QImageReader &reader) {
    const auto format = reader.format();
    if (format != "ico" && format != "cur" && format != "icns")
        return;
    const int count = reader.imageCount();
    if (count <= 1)
        return;
    int best = 0;
    qint64 largest = 0;
    for (int i = 0; i < count && reader.jumpToImage(i); ++i) {
        const QSize size = reader.size();
        const qint64 area = qint64(size.width()) * size.height();
        if (size.isValid() && area > largest) {
            best = i;
            largest = area;
        }
    }
    reader.jumpToImage(best);
}

const QStringList &QtDecoder::formats() {
    static const QStringList supported = [] {
        QStringList result{QStringLiteral("icns")};
        for (QByteArray arr : QImageReader::supportedImageFormats()) {
            if (arr == "pdf" || arr == "icns")
                continue; // The PDF adapter supplies the catalog and page renderer.
            result.append(QString::fromLatin1(arr));
        }
        qDebug() << "Qt plugin formats:" << result;
        return result;
    }();
    return supported;
}

ExifOrientation mapQtTransformationToExifOrientation(QImageIOHandler::Transformations transformation) {
    switch(transformation) {
    case QImageIOHandler::TransformationNone:
        return ExifOrientation::Horizontal;
    case QImageIOHandler::TransformationMirror:
        return ExifOrientation::MirrorHorizontal;
    case QImageIOHandler::TransformationFlip:
        return ExifOrientation::MirrorVertical;
    case QImageIOHandler::TransformationRotate180:
        return ExifOrientation::Rotate180;
    case QImageIOHandler::TransformationRotate90:
        return ExifOrientation::Rotate90CW;
    case QImageIOHandler::TransformationMirrorAndRotate90:
        return ExifOrientation::MirrorHorizontalAndRotate90CW;
    case QImageIOHandler::TransformationFlipAndRotate90:
        return ExifOrientation::MirrorHorizontalAndRotate270CW;
    case QImageIOHandler::TransformationRotate270:
        return ExifOrientation::Rotate270CW;
    default:
        return ExifOrientation::Horizontal;
    }
}

bool QtDecoder::readMetadata(ImageInfo& result) {
    if (!isFormatSupported(result.formatHint())) {
        return false;
    }

    if (isExtensionMatch(result.formatHint(), {"icns"})) {
        result.imageSize = IcnsCodec::size(result.path);
        if (!result.imageSize.isEmpty()) {
            result.orientation = ExifOrientation::Horizontal;
            return true;
        }
    }
    QImageReader reader(result.path);
    if (!reader.canRead())
        return false;
    selectLargestIconFrame(reader);
    ExifOrientation orientation = mapQtTransformationToExifOrientation(reader.transformation());
    result.imageSize = rotateToOrientation(reader.size(), orientation);
    return true;
}

QStringList QtDecoder::supportedFormats() {
    return formats();
}

static QImage readQtImage(const QByteArray &data, QSize targetSize, bool thumbnail) {
    if (data.startsWith("icns")) {
        QImage icon = IcnsCodec::decode(data, targetSize);
        if (!icon.isNull())
            return icon;
        // A platform plugin may support additional legacy representations.
    }
    QBuffer buf(const_cast<QByteArray *>(&data));
    buf.open(QIODevice::ReadOnly);

    QImageReader reader(&buf);
    if (thumbnail)
        selectLargestIconFrame(reader);
    if (targetSize.isValid()) {
        // A requested thumbnail size is a bounding box, not permission to
        // stretch the source (metadata may not have arrived at admission).
        reader.setScaledSize(reader.size().scaled(targetSize, Qt::KeepAspectRatio));
    }

    QImage img = reader.read();
    if (img.isNull()) {
        qDebug() << "Could not decode image";
    }
    return img;
}

QImage QtDecoder::decode(const QString &, const QByteArray &data, QSize targetSize) {
    return readQtImage(data, targetSize, false);
}

QImage QtDecoder::decodeThumbnail(const QString &, const QByteArray &data, QSize, QSize) {
    return readQtImage(data, {}, true);
}
