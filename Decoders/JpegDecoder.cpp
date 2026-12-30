#include "JpegDecoder.h"
#include "JpegGainMap.h"
#include "DisplayColorSpace.h"
#include "ThumbnailPixelFormat.h"

#include <QFile>
#include <QDebug>
#include <QColorSpace>
#include <QtEndian>

#include <iostream>
#include "TinyEXIF.h"
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <jpeglib.h>
#include <turbojpeg.h>

REGISTER_DECODER_DEFINITION(JpegDecoder)

static const QStringList JpegExtensions = {"jpg", "jpeg", "jpe", "jfif"};

bool ZoinGallery::jpegHasIsoGainMap(const QString &path)
{
    static constexpr char identifier[] = "urn:iso:std:iso:ts:21496:-1";
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.read(2) != QByteArray::fromHex("ffd8"))
        return false;

    // The primary image declares ISO 21496-1 in its APP2 header. There is
    // no need to read either the base image or the compressed gain map.
    while (!file.atEnd()) {
        char marker = 0;
        if (!file.getChar(&marker) || uchar(marker) != 0xff)
            return false;
        do {
            if (!file.getChar(&marker))
                return false;
        } while (uchar(marker) == 0xff);
        if (uchar(marker) == 0xda || uchar(marker) == 0xd9)
            return false;

        uchar lengthBytes[2];
        if (file.read(reinterpret_cast<char *>(lengthBytes), sizeof(lengthBytes)) != sizeof(lengthBytes))
            return false;
        const int length = qFromBigEndian<quint16>(lengthBytes);
        if (length < 2 || length - 2 > file.size() - file.pos())
            return false;
        const auto next = file.pos() + length - 2;
        if (uchar(marker) == 0xe2 && length >= 2 + int(sizeof(identifier))
            && file.read(sizeof(identifier)) == QByteArrayView(identifier, sizeof(identifier)))
            return true;
        if (!file.seek(next))
            return false;
    }
    return false;
}

struct JpegIccErrorManager {
    jpeg_error_mgr pub;
    jmp_buf setjmpBuffer;
};

static void jpegIccErrorExit(j_common_ptr cinfo) {
    auto *errorManager = reinterpret_cast<JpegIccErrorManager *>(cinfo->err);
    longjmp(errorManager->setjmpBuffer, 1);
}

static QByteArray readJpegIccProfile(const QByteArray &data) {
    jpeg_decompress_struct cinfo {};
    JpegIccErrorManager errorManager;

    cinfo.err = jpeg_std_error(&errorManager.pub);
    errorManager.pub.error_exit = jpegIccErrorExit;

    if (setjmp(errorManager.setjmpBuffer)) {
        if (cinfo.global_state != 0) {
            jpeg_destroy_decompress(&cinfo);
        }
        return {};
    }

    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, reinterpret_cast<const unsigned char *>(data.constData()),
                 static_cast<unsigned long>(data.size()));
    jpeg_save_markers(&cinfo, JPEG_APP0 + 2, 0xFFFF);

    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        return {};
    }

    JOCTET *iccData = nullptr;
    unsigned int iccDataSize = 0;
    QByteArray profile;
    if (jpeg_read_icc_profile(&cinfo, &iccData, &iccDataSize) && iccData && iccDataSize) {
        profile = QByteArray(reinterpret_cast<const char *>(iccData), static_cast<qsizetype>(iccDataSize));
    }
    std::free(iccData);

    jpeg_destroy_decompress(&cinfo);
    return profile;
}

static QColorSpace jpegColorSpace(const QByteArray &data) {
    const QByteArray iccProfile = readJpegIccProfile(data);
    if (!iccProfile.isEmpty()) {
        const QColorSpace colorSpace = QColorSpace::fromIccProfile(iccProfile);
        if (colorSpace.isValid()) {
            return colorSpace;
        }
    }
    return QColorSpace(QColorSpace::SRgb);
}

QSize getJPEGSize(const uchar* mappedFile, qint64 fileSize)
{
    if (fileSize < 2 || mappedFile[0] != 0xFF || mappedFile[1] != 0xD8) {
        return QSize(0, 0);  // Not a valid JPEG file
    }

    qint64 pos = 2;
    while (pos + 9 < fileSize) {  // Need at least 9 bytes for marker, size, and dimensions
        if (mappedFile[pos] != 0xFF) {
            return QSize(0, 0);  // Invalid marker
        }

        uchar marker = mappedFile[pos + 1];
        if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8) {
            // Found Start of Frame marker
            quint16 height = (mappedFile[pos + 5] << 8) | mappedFile[pos + 6];
            quint16 width = (mappedFile[pos + 7] << 8) | mappedFile[pos + 8];
            return QSize(width, height);
        }

        // Move to the next marker
        quint16 segmentLength = (mappedFile[pos + 2] << 8) | mappedFile[pos + 3];
        pos += 2 + segmentLength;
    }

    return QSize(0, 0);  // Couldn't find resolution information
}


bool JpegDecoder::readMetadata(ImageInfo &result) {
    if (!isFormatSupported(result.formatHint())) {
        return false;
    }

    QFile f(result.path);
    if (!f.open(QFile::ReadOnly)) {
        return false;
    }
    uchar *mappedFile = f.map(0, f.size());
    if (!mappedFile) {
        return false;
    }

    result.imageSize = getJPEGSize(mappedFile, f.size());

    TinyEXIF::EXIFInfo exifInfo;
    if (exifInfo.parseFrom(mappedFile, f.size()) == TinyEXIF::PARSE_SUCCESS) {
        result.orientation = readOrientationFromExif(exifInfo);
        result.exif = readExifToMap(exifInfo);
        result.typedFileFields = readTypedFileFields(exifInfo);
        if (!result.imageSize.isValid()) {
            result.imageSize = readResolutionFromExif(exifInfo);
        }
    }

    result.exif["Size"] = f.size();

    f.unmap(mappedFile);
    return result.imageSize.isValid();
}

ExifOrientation JpegDecoder::readOrientationFromExif(const TinyEXIF::EXIFInfo &exifInfo) {
    return static_cast<ExifOrientation>(exifInfo.Orientation);
}

QSize JpegDecoder::readResolutionFromExif(const TinyEXIF::EXIFInfo &exifInfo) {
    return QSize(exifInfo.ImageWidth, exifInfo.ImageHeight);
}

QStringList JpegDecoder::supportedFormats() {
    return JpegExtensions;
}

QImage JpegDecoder::decode(const QString& mimeType, const QByteArray &data, QSize targetSize) {
    return decodePixels(mimeType, data, targetSize, {});
}

QImage JpegDecoder::decodeThumbnail(const QString &mimeType, const QByteArray &data,
                                    QSize decodeTarget, QSize thumbnailBounds) {
    return decodePixels(mimeType, data, decodeTarget, thumbnailBounds);
}

QImage JpegDecoder::decodePixels(const QString &mimeType, const QByteArray &data,
                                 QSize targetSize, QSize thumbnailBounds) {
    if (mimeType != "image/jpeg") {
        return QImage();
    }

    const unsigned char* _compressedImage = reinterpret_cast<const uint8_t *>(data.constData());
    long unsigned int _jpegSize = data.size();

    int jpegSubsamp, jpegColorspace, width, height;

    tjhandle _jpegDecompressor = tjInitDecompress();

    int res = tjDecompressHeader3(_jpegDecompressor, _compressedImage, _jpegSize, &width, &height, &jpegSubsamp, &jpegColorspace);
    if (res == -1) {
        if (tjGetErrorCode(_jpegDecompressor) == TJERR_FATAL) {
            qDebug() << "JPEG header decode error:" << tjGetErrorStr2(_jpegDecompressor) << "," << _compressedImage << _jpegSize << width << height;
            tjDestroy(_jpegDecompressor);
            return QImage();
        }
    }

    int num = 0;
    tjscalingfactor *factors = tjGetScalingFactors(&num);
    int denomIndex = 0;
    // Empty size is the native-resolution contract used by the viewer;
    // libjpeg-turbo also exposes upscale factors, so find 1/1 explicitly.
    if (targetSize.isEmpty()) {
        targetSize = QSize(width, height);
    }
    const QSize encodedSize(width, height);
    for (; denomIndex < num; denomIndex++) {
        int scaledWidth = TJSCALED(width, factors[denomIndex]);
        int scaledHeight = TJSCALED(height, factors[denomIndex]);
        //qDebug() << denomIndex << scaledWidth << "x" << scaledHeight;
        if (scaledWidth < targetSize.width() || scaledHeight < targetSize.height()) {
            denomIndex--;
            break;
        }
    }
    denomIndex = qBound(0, denomIndex, num - 1);

    // Higher quality due to increased base resolution
    // denomIndex--;
    // denomIndex = qBound(0, denomIndex, num - 1);

    width = TJSCALED(width, factors[denomIndex]);
    height = TJSCALED(height, factors[denomIndex]);
    //    qDebug() << "Chosen" << denomIndex << "of" << num << width << "x" << height << ", req" << targetSize;

    const QColorSpace colorSpace = jpegColorSpace(data);
    const qint64 pixelCount = qint64(width) * height;
    const bool decodeRgb32 = ZoinGallery::canDecodeThumbnailAsRgb32(
            QSize(width, height), thumbnailBounds)
        && pixelCount <= std::numeric_limits<int>::max() / 4
        && colorSpace == DisplayColorSpace::current();
    // QImage's RGB32 is the native-endian word 0xffRRGGBB. TurboJPEG's
    // alpha-bearing output formats fill the fourth byte with 0xff.
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
    const int rgb32PixelFormat = TJPF_BGRA;
#else
    const int rgb32PixelFormat = TJPF_ARGB;
#endif
    const int pixelFormat = decodeRgb32 ? rgb32PixelFormat : TJPF_RGB;
    const auto imageFormat = decodeRgb32 ? QImage::Format_RGB32 : QImage::Format_RGB888;
    int pitch = TJPAD(width * tjPixelSize[pixelFormat]);
    unsigned char *buffer = new unsigned char[pitch * height];

    // The approximate IDCT was mostly hidden while the viewer
    // blurred native pixels, but a pixel-exact 1:1 path exposes its extra
    // ringing and block-boundary error.  Preserve the fast scaled decode for
    // ordinary thumbnails; full-resolution viewer pixels must be authoritative.
    const int decodeFlags = QSize(width, height) == encodedSize
        ? TJFLAG_ACCURATEDCT : TJFLAG_FASTDCT;
    res = tjDecompress2(_jpegDecompressor, _compressedImage, _jpegSize, buffer,
                        width, pitch, height, pixelFormat,
                        decodeFlags);
    if (res == -1) {
        if (tjGetErrorCode(_jpegDecompressor) == TJERR_FATAL) {
            qDebug() << "JPEG decode error:" << tjGetErrorStr2(_jpegDecompressor) << ",";
            delete[] buffer;
            tjDestroy(_jpegDecompressor);
            return QImage();
        }
    }
    tjDestroy(_jpegDecompressor);

    QImage img(buffer, width, height, pitch, imageFormat,
               [](void *ptr) { delete[] static_cast<unsigned char *>(ptr); }, buffer);
    img.setColorSpace(colorSpace);
    /*int taken3 = t.restart();
    qDebug() << "time:" << path << taken << taken2 << taken3;*/
    // static int index = 0;
    // img.save(QString("c:\\tmp\\%1.png").arg(index++));
    return img;
}
