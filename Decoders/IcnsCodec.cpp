#include "IcnsCodec.h"

#include <QBuffer>
#include <QFile>
#include <QHash>
#include <QtEndian>

#include <algorithm>

namespace {
struct Frame {
    int edge;
    int offset;
    int length;
    QByteArray type;
};
struct Directory {
    QList<Frame> frames;
    QHash<int, int> masks;
};

// Only read chunk headers and PNG dimensions during metadata discovery.
// The file can contain a table of contents, duplicate sizes and retina variants.
Directory directory(QIODevice &file)
{
    Directory result;
    const auto header = file.read(8);
    if (header.size() != 8 || !header.startsWith("icns"))
        return {};
    const auto end = qFromBigEndian<quint32>(header.constData() + 4);
    if (end > file.size() || end > 32 * 1024 * 1024)
        return {};
    int offset = 8;
    for (int count = 0; offset < int(end); ++count) {
        if (count >= 256 || int(end) - offset < 8 || !file.seek(offset))
            return {};
        const auto chunk = file.read(8);
        if (chunk.size() != 8)
            return {};
        const auto length = qFromBigEndian<quint32>(chunk.constData() + 4);
        if (length < 8 || length > end - offset)
            return {};
        const auto tag = chunk.left(4);
        Frame frame{0, offset + 8, int(length) - 8, tag};
        offset += int(length);
        if (frame.length > 8 * 1024 * 1024)
            continue;
        if (tag.endsWith("8mk")) {
            for (int edge : {16, 32, 48, 128})
                if (frame.length == edge * edge)
                    result.masks.insert(edge, frame.offset);
            continue;
        }
        const auto prefix = file.read(std::min(frame.length, 24));
        if (tag.startsWith("ic") && prefix.size() == 24
            && prefix.startsWith("\x89PNG\r\n\x1a\n") && prefix.mid(12, 4) == "IHDR") {
            const auto width = qFromBigEndian<quint32>(prefix.constData() + 16);
            const auto height = qFromBigEndian<quint32>(prefix.constData() + 20);
            if (width != height || !width || width > 1024)
                continue;
            frame.edge = int(width);
            frame.type = "png";
        } else if (prefix.startsWith("ARGB") && (tag == "ic04" || tag == "ic05" || tag == "ic11")) {
            frame.edge = tag == "ic04" ? 16 : 32;
            frame.type = "argb";
        } else if (tag == "is32" || tag == "il32" || tag == "ih32" || tag == "it32") {
            frame.edge = tag == "is32" ? 16 : tag == "il32" ? 32 : tag == "ih32" ? 48 : 128;
        } else {
            continue;
        }
        result.frames.append(frame);
    }
    std::stable_sort(result.frames.begin(), result.frames.end(), [](const Frame &a, const Frame &b) {
        return a.edge > b.edge;
    });
    return result;
}

// Classic icons store separate PackBits-like color planes and an optional
// alpha mask. Newer ARGB chunks encode alpha as the first plane instead.
QImage decodePlanes(const QByteArray &data, const Frame &frame, int mask)
{
    const int pixels = frame.edge * frame.edge;
    const bool argb = frame.type == "argb";
    QByteArrayView src(data.constData() + frame.offset, frame.length);
    if (argb || (frame.type == "it32" && src.startsWith(QByteArrayView("\0\0\0\0", 4))))
        src = src.sliced(4);
    QImage image(frame.edge, frame.edge, QImage::Format_ARGB32);
    if (image.isNull())
        return {};
    QByteArray planes(4 * pixels, Qt::Uninitialized);
    if (!argb) {
        if (mask)
            std::copy_n(data.constData() + mask, pixels, planes.data());
        else
            std::fill_n(planes.data(), pixels, char(255));
    }
    for (int channel = argb ? 0 : 1; channel < 4; ++channel) {
        auto *out = planes.data() + channel * pixels;
        for (int pos = 0; pos < pixels;) {
            if (src.empty())
                return {};
            const int control = uchar(src.front());
            src = src.sliced(1);
            const int n = control < 128 ? control + 1 : control - 125;
            const int consumed = control < 128 ? n : 1;
            if (n > pixels - pos || consumed > src.size())
                return {};
            if (control < 128)
                std::copy_n(src.data(), n, out + pos);
            else
                std::fill_n(out + pos, n, src.front());
            src = src.sliced(consumed);
            pos += n;
        }
    }
    const auto *p = reinterpret_cast<const uchar *>(planes.constData());
    auto *out = reinterpret_cast<QRgb *>(image.bits());
    for (int i = 0; i < pixels; ++i)
        out[i] = qRgba(p[pixels + i], p[2 * pixels + i], p[3 * pixels + i], p[i]);
    return image;
}
}

QSize IcnsCodec::size(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto icons = directory(file);
    if (icons.frames.isEmpty())
        return {};
    const int edge = icons.frames.first().edge;
    return {edge, edge};
}

QImage IcnsCodec::decode(const QByteArray &data, QSize target)
{
    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    const auto icons = directory(buffer);
    for (const auto &frame : icons.frames) {
        QImage image = frame.type == "png"
            ? QImage::fromData(reinterpret_cast<const uchar *>(data.constData() + frame.offset),
                               frame.length, "PNG")
            : decodePlanes(data, frame, icons.masks.value(frame.edge));
        if (image.isNull())
            continue;
        if (!target.isEmpty() && (target.width() < frame.edge || target.height() < frame.edge))
            return image.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        return image;
    }
    return {};
}
