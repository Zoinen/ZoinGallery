#include "PngDecoder.h"
#include "PagedImageDocument.h"
#include "ImageFile.h"

#include <png.h>
#include <cstdio>
#include <cstring>

#include <QColorSpace>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QScopedPointer>

REGISTER_DECODER_DEFINITION(PngDecoder)

QStringList PngDecoder::supportedFormats() {
    return {"png"};
}

bool PngDecoder::readMetadata(ImageInfo &result) {
    if (!isFormatSupported(result.formatHint())) {
        return false;
    }

    auto fileDeleter = [](FILE* f) { if (f) fclose(f); };
    std::unique_ptr<FILE, decltype(fileDeleter)> file(fopen(result.path.toUtf8().constData(), "rb"), fileDeleter);
    if (!file) {
        qDebug() << "Failed to open file:" << result.path;
        return false;
    }

    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) {
        qDebug() << "Failed to create PNG read struct";
        return false;
    }

    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        qDebug() << "Failed to create PNG info struct";
        return false;
    }

    if (setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        qDebug() << "Error reading PNG file";
        return false;
    }

    png_init_io(png, file.get());
    png_read_info(png, info);

    result.imageSize = QSize(png_get_image_width(png, info), png_get_image_height(png, info));

    // Read text chunks (tEXt, zTXt, and iTXt)
    png_textp text_ptr;
    int num_text;
    QVariantList pngData;
    if (png_get_text(png, info, &text_ptr, &num_text) > 0) {
        for (int i = 0; i < num_text; i++) {
            QVariantMap map;
            map[QString(text_ptr[i].key)] = QString(text_ptr[i].text);
            pngData.append(map);
        }
    }
    result.exif["png_data"] = pngData;

    png_destroy_read_struct(&png, &info, nullptr);
    return true;
}

namespace {
struct PngInput {
    QByteArrayView remaining;
    QImage image;
};

void readBytes(png_structp png, png_bytep destination, png_size_t length)
{
    auto &input = *static_cast<PngInput *>(png_get_io_ptr(png));
    if (length > size_t(input.remaining.size()))
        png_error(png, "Truncated PNG");
    std::memcpy(destination, input.remaining.data(), length);
    input.remaining = input.remaining.sliced(qsizetype(length));
}
}

QImage PngDecoder::decode(const QString &mimeType, const QByteArray &data, QSize)
{
    if (mimeType != QStringLiteral("image/png") || data.size() < 8
        || png_sig_cmp(reinterpret_cast<png_const_bytep>(data.constData()), 0, 8) != 0)
        return {};

    auto input = std::make_unique<PngInput>();
    input->remaining = data;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png)
        return {};
    png_infop info = png_create_info_struct(png);
    if (!info || setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        return {};
    }

    png_set_read_fn(png, input.get(), readBytes);
    png_read_info(png, info);
    const QSize size(int(png_get_image_width(png, info)), int(png_get_image_height(png, info)));
    const int colorType = png_get_color_type(png, info);
    // Keep Qt's general PNG path for ordinary files. A large 16-bit PNG
    // exceeds its allocation limit, so decode the SDR fallback straight to
    // 8 bits. The native HDR presentation reads the original independently.
    if (png_get_bit_depth(png, info) != 16 || ZoinGallery::validPageRaster(size)
        || !ZoinGallery::validPageSourceRaster(size)) {
        png_destroy_read_struct(&png, &info, nullptr);
        return {};
    }
    const bool alpha = (colorType & PNG_COLOR_MASK_ALPHA) || png_get_valid(png, info, PNG_INFO_tRNS);
    if (png_get_valid(png, info, PNG_INFO_tRNS))
        png_set_tRNS_to_alpha(png);
    if (!(colorType & PNG_COLOR_MASK_COLOR))
        png_set_gray_to_rgb(png);
    if (!alpha)
        png_set_filler(png, 65535, PNG_FILLER_AFTER);
    png_set_scale_16(png);
    const int passes = png_set_interlace_handling(png);
    png_read_update_info(png, info);

    input->image = QImage(size, alpha ? QImage::Format_RGBA8888 : QImage::Format_RGBX8888);
    if (input->image.isNull() || png_get_rowbytes(png, info) != png_size_t(input->image.bytesPerLine())) {
        png_destroy_read_struct(&png, &info, nullptr);
        return {};
    }
    for (int pass = 0; pass < passes; ++pass) {
        for (int y = 0; y < size.height(); ++y)
            png_read_row(png, input->image.scanLine(y), nullptr);
    }
    png_read_end(png, nullptr);

    QColorSpace colorSpace;
#ifdef PNG_cICP_SUPPORTED
    png_byte primaries = 0, transfer = 0, matrix = 0, fullRange = 0;
    if (png_get_cICP(png, info, &primaries, &transfer, &matrix, &fullRange)
        && primaries == 9 && matrix == 0 && fullRange == 1) {
        if (transfer == 16)
            colorSpace = QColorSpace::Bt2100Pq;
        else if (transfer == 18)
            colorSpace = QColorSpace::Bt2100Hlg;
    }
#endif
    if (!colorSpace.isValid()) {
        png_charp profileName = nullptr;
        png_bytep profileBytes = nullptr;
        png_uint_32 profileLength = 0;
        int compression = 0;
        if (png_get_iCCP(png, info, &profileName, &compression, &profileBytes, &profileLength))
            colorSpace = QColorSpace::fromIccProfile(
                QByteArray(reinterpret_cast<const char *>(profileBytes), profileLength));
    }
    input->image.setColorSpace(colorSpace);
    png_destroy_read_struct(&png, &info, nullptr);
    return std::move(input->image);
}
