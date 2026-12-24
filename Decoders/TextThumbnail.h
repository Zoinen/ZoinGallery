#pragma once

#include <QImage>
#include <QString>

namespace ZoinGallery::TextThumbnail {

// A single page serves every panel mode, zoom level and device scale.
inline constexpr QSize PageSize{512, 640};
inline constexpr qint64 PrefixBytes = 4096;
inline constexpr auto Transform = "text-page-v1";
inline constexpr auto OfficeTransform = "office-page-v1";

QImage render(QByteArrayView prefix, const QString &name);

} // namespace ZoinGallery::TextThumbnail
