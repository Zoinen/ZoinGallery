#include "MacTiffGainMap.h"
#include "Decoders/PagedImageDocument.h"

#import <CoreImage/CoreImage.h>

#include <QFile>
#include <QtCore/private/qcore_mac_p.h>
#include <QtEndian>
#include <tiffio.h>

#include <array>
#include <cmath>
#include <memory>
#include <vector>

namespace ZoinGallery {
namespace {

constexpr uint32_t GainMapSubfile = 32;
constexpr uint16_t GainMapPhotometric = 52553;
constexpr uint32_t GainMapMetadataTag = 52557;

struct GainMapMetadata {
    float headroom = 1;
    std::array<float, 3> minimum;
    std::array<float, 3> maximum;
    std::array<float, 3> inverseGamma;
    std::array<float, 3> baseOffset;
    std::array<float, 3> alternateOffset;
};

bool parseMetadata(TIFF *tiff, GainMapMetadata &result)
{
    const auto *field = TIFFFindField(tiff, GainMapMetadataTag, TIFF_UNDEFINED);
    if (!field || !TIFFFieldPassCount(field) || TIFFFieldReadCount(field) != TIFF_VARIABLE2)
        return false;
    uint32_t size = 0;
    void *data = nullptr;
    if (!TIFFGetField(tiff, GainMapMetadataTag, &size, &data) || !data || size < 25)
        return false;

    const auto *reader = static_cast<const uchar *>(data);
    if (qFromBigEndian<quint32>(reader) != 0 || qFromBigEndian<quint32>(reader + 4) != 0)
        return false;
    reader += 8;
    const uchar flags = *reader++;
    const int channels = flags & 0x80 ? 3 : 1;
    // This TIFF layout carries the base ICC profile. Only that application
    // space is defined here, since this layout has no alternate profile.
    if ((flags & 0x7f) != 0x40 || size != 25u + 40u * unsigned(channels))
        return false;

    const auto readFraction = [&reader](bool signedNumerator) {
        const auto numerator = qFromBigEndian<quint32>(reader);
        const auto denominator = qFromBigEndian<quint32>(reader + 4);
        reader += 8;
        const double value = signedNumerator ? double(qint32(numerator)) : double(numerator);
        return float(value / denominator);
    };
    const float baseHeadroom = readFraction(false);
    const float alternateHeadroom = readFraction(false);
    if (baseHeadroom != 0 || !std::isfinite(alternateHeadroom)
        || alternateHeadroom <= 0 || alternateHeadroom > 16)
        return false;
    result.headroom = std::exp2(alternateHeadroom);

    for (int channel = 0; channel < channels; ++channel) {
        const float minimum = readFraction(true);
        const float maximum = readFraction(true);
        const float gamma = readFraction(false);
        const float baseOffset = readFraction(true);
        const float alternateOffset = readFraction(true);
        if (!std::isfinite(minimum) || !std::isfinite(maximum) || minimum < -16 || maximum > 16
            || minimum > maximum || !std::isfinite(gamma) || gamma <= 0
            || !std::isfinite(baseOffset) || !std::isfinite(alternateOffset)
            || std::abs(baseOffset) > 16 || std::abs(alternateOffset) > 16)
            return false;
        for (int dest = channel; dest < 3; dest += channels) {
            result.minimum[dest] = minimum;
            result.maximum[dest] = maximum;
            result.inverseGamma[dest] = 1 / gamma;
            result.baseOffset[dest] = baseOffset;
            result.alternateOffset[dest] = alternateOffset;
        }
    }
    return true;
}

QImage readGainPixels(TIFF *tiff)
{
    uint32_t width = 0, height = 0;
    uint16_t bits = 0, channels = 0, planar = 0, sampleFormat = 0;
    TIFFGetField(tiff, TIFFTAG_IMAGEWIDTH, &width);
    TIFFGetField(tiff, TIFFTAG_IMAGELENGTH, &height);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_BITSPERSAMPLE, &bits);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLESPERPIXEL, &channels);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_PLANARCONFIG, &planar);
    TIFFGetFieldDefaulted(tiff, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
    if (width > INT_MAX || height > INT_MAX || !validPageSourceRaster(QSize(int(width), int(height)))
        || bits != 16 || (channels != 1 && channels != 3) || planar != PLANARCONFIG_CONTIG
        || sampleFormat != SAMPLEFORMAT_UINT || TIFFIsTiled(tiff)
        || TIFFScanlineSize64(tiff) != quint64(width) * channels * sizeof(quint16))
        return {};

    QImage image(int(width), int(height), QImage::Format_RGBX64);
    if (image.isNull())
        return {};
    std::vector<quint16> scanline(size_t(width) * channels);
    for (uint32_t y = 0; y < height; ++y) {
        if (TIFFReadScanline(tiff, scanline.data(), y) == -1)
            return {};
        auto *row = reinterpret_cast<QRgba64 *>(image.scanLine(y));
        for (uint32_t x = 0; x < width; ++x) {
            const auto *pixel = scanline.data() + x * channels;
            row[x] = channels == 1 ? QRgba64::fromRgba64(pixel[0], pixel[0], pixel[0], 65535)
                                  : QRgba64::fromRgba64(pixel[0], pixel[1], pixel[2], 65535);
        }
    }
    return image;
}

CIVector *vector(const std::array<float, 3> &values)
{
    return [CIVector vectorWithX:values[0] Y:values[1] Z:values[2]];
}

CGImageRef applyGainMap(CGImageRef base, const QImage &pixels, const GainMapMetadata &map)
{
    QCFType<CGColorSpaceRef> linear(CGColorSpaceCreateExtendedLinearized(CGImageGetColorSpace(base)));
    if (!linear || CGColorSpaceGetModel(linear) != kCGColorSpaceModelRGB)
        return nullptr;

    auto *baseImage = [CIImage imageWithCGImage:base];
    const QImage owner = pixels;
    auto *gainData = [[[NSData alloc] initWithBytesNoCopy:const_cast<uchar *>(owner.constBits())
        length:owner.sizeInBytes() deallocator:^(void *, NSUInteger) { (void)owner; }] autorelease];
    auto *gainImage = [CIImage imageWithBitmapData:gainData bytesPerRow:pixels.bytesPerLine()
        size:CGSizeMake(pixels.width(), pixels.height()) format:kCIFormatRGBA16 colorSpace:nil];
    const auto extent = baseImage.extent;
    gainImage = [gainImage imageByApplyingTransform:CGAffineTransformMakeScale(
        extent.size.width / pixels.width(), extent.size.height / pixels.height())];
    if (!gainImage)
        return nullptr;

    // ISO 21496-1 full expansion of an SDR base, in linear base RGB.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    static auto *kernel = [[CIColorKernel kernelWithString:
        @"kernel vec4 expand(__sample base, __sample gain, vec3 low, vec3 high,"
         " vec3 inverseGamma, vec3 baseOffset, vec3 alternateOffset) {"
         " vec3 logGain = mix(low, high, pow(clamp(gain.rgb, 0.0, 1.0), inverseGamma));"
         " return vec4((base.rgb + baseOffset) * exp2(logGain) - alternateOffset, 1.0);"
         " }"] retain];
#pragma clang diagnostic pop
    auto *hdr = [kernel applyWithExtent:extent arguments:@[baseImage, gainImage,
        vector(map.minimum), vector(map.maximum), vector(map.inverseGamma),
        vector(map.baseOffset), vector(map.alternateOffset)]];
    if (!hdr)
        return nullptr;
    auto *context = [CIContext contextWithOptions:@{
        kCIContextWorkingColorSpace: (id)static_cast<CGColorSpaceRef>(linear)}];
    QCFType<CGImageRef> image([context createCGImage:hdr fromRect:extent
        format:kCIFormatRGBAh colorSpace:linear]);
    if (!image)
        return nullptr;
    return CGImageRetain(image);
}

}

CGImageRef createTiffGainMapImage(const QString &path, CGImageRef base, float &headroom)
{
    const std::unique_ptr<TIFF, decltype(&TIFFClose)> tiff(
        TIFFOpen(QFile::encodeName(path).constData(), "r"), &TIFFClose);
    if (!tiff)
        return nullptr;

    uint16_t count = 0;
    uint64_t *subIfds = nullptr;
    if (!TIFFGetField(tiff.get(), TIFFTAG_SUBIFD, &count, &subIfds) || count == 0)
        return nullptr;
    const std::vector<uint64_t> offsets(subIfds, subIfds + count);
    for (auto offset : offsets) {
        if (!TIFFSetSubDirectory(tiff.get(), offset))
            continue;
        uint32_t kind = 0;
        uint16_t photometric = 0;
        TIFFGetField(tiff.get(), TIFFTAG_SUBFILETYPE, &kind);
        TIFFGetField(tiff.get(), TIFFTAG_PHOTOMETRIC, &photometric);
        if ((kind & GainMapSubfile) == 0 || photometric != GainMapPhotometric)
            continue;
        GainMapMetadata metadata{};
        if (!parseMetadata(tiff.get(), metadata))
            continue;
        const auto gain = readGainPixels(tiff.get());
        if (!gain.isNull()) {
            if (auto image = applyGainMap(base, gain, metadata)) {
                headroom = metadata.headroom;
                return image;
            }
        }
    }
    return nullptr;
}

}
