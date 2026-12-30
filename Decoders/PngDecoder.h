#ifndef PNGMETADATAREADER_H
#define PNGMETADATAREADER_H

#include "ImageDecoderInterface.h"
#include "ImageFile.h"

class PngDecoder : public ImageDecoderInterface {
    REGISTER_DECODER_DECLARATION(PngDecoder, 0)

public:
    QStringList supportedFormats() override;

    bool readMetadata(ImageInfo& result) override;
    bool readPreviewAndMime(ImageData &) override { return false; }
    QImage decode(const QString &mimeType, const QByteArray &data, QSize targetSize) override;
};

#endif // PNGMETADATAREADER_H
