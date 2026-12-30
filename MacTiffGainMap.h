#pragma once

#include <CoreGraphics/CGImage.h>

class QString;

namespace ZoinGallery {

CGImageRef createTiffGainMapImage(const QString &path, CGImageRef base, float &headroom);

}
