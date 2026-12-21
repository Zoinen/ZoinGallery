#pragma once

#include <QImage>

namespace IcnsCodec {
QSize size(const QString &path);
QImage decode(const QByteArray &data, QSize target);
}
