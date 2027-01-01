pragma ComponentBehavior: Bound

import QtQuick

Item {
    id: layer

    required property GalleryEntryDelegateBase entry
    required property url imageSource
    required property bool activePresentation
    readonly property int sourceStatus: sourceImage.status

    Image {
        id: sourceImage
        property string readyEntryId: ""
        onStatusChanged: {
            if (status === Image.Ready && layer.activePresentation)
                readyEntryId = layer.entry.entryId
        }
        objectName: layer.activePresentation
                    ? "galleryThumbnailImage-" + layer.entry.viewIndex : ""
        x: Math.round((parent.width - width) * layer.entry.renderDpr / 2)
           / layer.entry.renderDpr
        y: 0
        width: layer.entry.compactImageContentWidth
        height: parent.height
        source: {
            const url = layer.imageSource.toString()
            if (!url.startsWith("image://") || !url.includes("/zg-thumb-")
                    || width <= 0 || height <= 0)
                return layer.imageSource
            const dpr = layer.entry.renderDpr
            return url + "?thumbnail-rounded=" + Math.round(width * dpr)
                + "x" + Math.round(height * dpr) + "x" + dpr
        }
        sourceSize: Qt.size(
            Math.max(1, Math.round(width * layer.entry.renderDpr)),
            Math.max(1, Math.round(height * layer.entry.renderDpr)))
        fillMode: Image.PreserveAspectFit
        verticalAlignment: layer.entry.iconsMode ? Image.AlignBottom : Image.AlignVCenter
        asynchronous: false
        // Managed IDs identify immutable, already decoded thumbnails. The
        // rounding query separates the physical sizes of their compact rasters.
        cache: source.toString().startsWith("image://")
            && source.toString().includes("/zg-thumb-")
        retainWhileLoading: layer.activePresentation && readyEntryId === layer.entry.entryId
        smooth: true
        visible: source.toString() !== ""
        readonly property var pixelCorrection:
            layer.entry.iconPixelAlignment(sourceImage)
        transform: Translate {
            x: (sourceImage.pixelCorrection ? sourceImage.pixelCorrection.offsetX : 0)
            y: (sourceImage.pixelCorrection ? sourceImage.pixelCorrection.offsetY : 0)
        }
    }
}
