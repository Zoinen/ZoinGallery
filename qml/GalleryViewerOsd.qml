pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.impl as ControlsImpl
import QtQuick.Layouts
import QtQuick.Effects
import ZoinGallery.PixelGrid

// Host-independent chrome backed by the same catalog, metadata and thumbnail
// provider as the panel. The filmstrip virtualizes delegates rather than
// building a second list of image data.
Item {
    id: osd
    objectName: "galleryViewerOsd"
    required property Item viewer
    readonly property real rightChromeInset: width - filmstripPanel.x
    readonly property var session: viewer.session
    readonly property var images: session ? session.imageModel : null
    readonly property string hdrDescription: {
        switch (viewer.imageHdrFormat) {
        case "iso-gain-map": return qsTr("ISO 21496-1 gain map")
        case "apple-gain-map": return qsTr("Apple gain map")
        case "pq": return qsTr("PQ (ST 2084)")
        case "hlg": return qsTr("HLG")
        case "linear": return qsTr("Linear floating-point")
        case "raw-hdr": return qsTr("Camera RAW HDR")
        case "extended-range": return qsTr("Extended range")
        default: return ""
        }
    }
    function snap(value) {
        const dpr = Math.max(0.01, viewer.devicePixelRatio)
        return Math.round(value * dpr) / dpr
    }
    property var exif: []
    readonly property color background: Qt.hsla(viewer.theme.dialogBackground.hslHue,
            viewer.theme.dialogBackground.hslSaturation * 0.3,
            Math.min(1, viewer.theme.dialogBackground.hslLightness + 0.075), 0.92)

    function refresh() {
        exif = session ? session.imageExifAt(viewer.presentedIndex) : []
    }
    function syncCursor() {
        refresh()
        if (images) {
            strip.currentIndex = images.mapFromSourceRow(viewer.presentedIndex)
            strip.positionViewAtIndex(strip.currentIndex, ListView.Contain)
        }
    }
    Component.onCompleted: syncCursor()
    onVisibleChanged: {
        if (visible) syncCursor()
        if (Qt.application.arguments.indexOf("--debug-viewer-osd") >= 0)
            console.debug("[FIX:viewer-osd] visible=", visible,
                          "row=", viewer.presentedIndex)
    }
    Connections {
        target: osd.viewer
        function onPresentedIndexChanged() { osd.syncCursor() }
    }
    Connections {
        target: osd.session ? osd.session.model : null
        function onDataChanged() {
            if (osd.visible) Qt.callLater(osd.refresh)
        }
        function onModelReset() { Qt.callLater(osd.syncCursor) }
        function onRowsInserted() { Qt.callLater(osd.syncCursor) }
    }

    Rectangle {
        id: filenamePanel
        objectName: "galleryViewerOsdFilenamePanel"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.leftMargin: 12
        anchors.topMargin: 12
        width: Math.max(0, Math.min(osd.width - filmstripPanel.width - 48,
                                   filename.implicitWidth + 24))
        height: filename.implicitHeight + 16
        radius: 8
        color: osd.background
        Text {
            id: filename
            objectName: "galleryViewerOsdFilename"
            anchors.fill: parent
            anchors.margins: 8
            text: osd.session ? osd.session.entryNameAt(osd.viewer.presentedIndex) : ""
            color: osd.viewer.theme.text
            horizontalAlignment: Text.AlignLeft
            elide: Text.ElideMiddle
        }
    }

    Rectangle {
        id: metadataPanel
        objectName: "galleryViewerExif"
        x: 12
        y: filenamePanel.y + filenamePanel.height + 12
        width: Math.min(220, osd.width * 0.35)
        height: Math.min(metadata.contentHeight + 24 + hdrRowHeight, osd.height - y - 12)
        color: osd.background
        radius: 8
        readonly property real hdrRowHeight: hdrSection.visible ? hdrSection.height + osd.snap(12) : 0
        Item {
            id: hdrSection
            x: osd.snap(12)
            y: osd.snap(12)
            width: osd.snap(Math.max(0, metadataPanel.width - 24))
            height: osd.snap(hdrOutput.y + hdrOutput.implicitHeight)
            visible: osd.hdrDescription !== ""

            ControlsImpl.IconImage {
                id: hdrIcon
                objectName: "galleryViewerHdrIcon"
                width: osd.snap(16)
                height: width
                y: osd.snap((hdrTitle.implicitHeight - height) / 2)
                source: "../resources/ExifHdr.svg"
                sourceSize: Qt.size(16, 16)
                color: osd.viewer.theme.mutedText
                fillMode: Image.PreserveAspectFit
                Accessible.ignored: true
                transform: Translate {
                    x: hdrIcon.PixelGridAlignment.offsetX
                    y: hdrIcon.PixelGridAlignment.offsetY
                }
            }
            Text {
                id: hdrTitle
                objectName: "galleryViewerHdrTitle"
                x: hdrIcon.width + osd.snap(7)
                width: Math.max(0, hdrSection.width - x)
                text: qsTr("HDR")
                font.bold: true
                color: osd.viewer.theme.mutedText
                renderType: Text.NativeRendering
                transform: Translate {
                    x: hdrTitle.PixelGridAlignment.offsetX
                    y: hdrTitle.PixelGridAlignment.offsetY
                }
            }
            Text {
                id: hdrText
                objectName: "galleryViewerHdrFormat"
                y: osd.snap(hdrTitle.implicitHeight + 2)
                width: hdrSection.width
                text: osd.hdrDescription
                wrapMode: Text.Wrap
                color: osd.viewer.theme.text
                renderType: Text.NativeRendering
                transform: Translate {
                    x: hdrText.PixelGridAlignment.offsetX
                    y: hdrText.PixelGridAlignment.offsetY
                }
            }
            Text {
                id: hdrOutput
                objectName: "galleryViewerHdrOutput"
                y: osd.snap(hdrText.y + hdrText.implicitHeight + 2)
                width: hdrSection.width
                text: osd.viewer.imageHdrActive
                    ? qsTr("Display HDR · %1×").arg(osd.viewer.imageHdrHeadroom.toFixed(2))
                    : osd.viewer.imageHdrEnabled ? qsTr("Display SDR")
                    : qsTr("Display SDR · HDR off")
                wrapMode: Text.Wrap
                color: osd.viewer.theme.text
                renderType: Text.NativeRendering
                transform: Translate {
                    x: hdrOutput.PixelGridAlignment.offsetX
                    y: hdrOutput.PixelGridAlignment.offsetY
                }
            }
        }
        Flickable {
            id: metadata
            anchors.fill: parent
            anchors.margins: 12
            anchors.topMargin: 12 + metadataPanel.hdrRowHeight
            clip: true
            contentHeight: fields.height
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar { }
            ColumnLayout {
                id: fields
                width: metadata.width
                spacing: 0
                Repeater {
                    model: osd.exif
                    delegate: RowLayout {
                        id: field
                        objectName: "galleryViewerExifField-" + index
                        required property int index
                        required property var modelData
                        Layout.fillWidth: true
                        Layout.topMargin: index > 0 && !!modelData.title ? 15 : 0
                        Layout.bottomMargin: 2
                        spacing: 7
                        Image {
                            visible: !!field.modelData.icon
                            source: field.modelData.icon || ""
                            Layout.preferredWidth: 16
                            Layout.preferredHeight: 16
                            layer.enabled: true
                            layer.effect: MultiEffect {
                                brightness: 1
                                colorization: 1
                                colorizationColor: osd.viewer.theme.mutedText
                            }
                        }
                        Text {
                            Layout.fillWidth: true
                            text: field.modelData.text || ""
                            color: field.modelData.title ? osd.viewer.theme.mutedText
                                                         : osd.viewer.theme.text
                            font.bold: !!field.modelData.title
                            wrapMode: Text.Wrap
                            MouseArea {
                                anchors.fill: parent
                                enabled: !!field.modelData.url
                                cursorShape: Qt.PointingHandCursor
                                onClicked: Qt.openUrlExternally(field.modelData.url)
                            }
                        }
                    }
                }
            }
        }
    }

    Rectangle {
        id: filmstripPanel
        objectName: "galleryViewerFilmstripPanel"
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.margins: 12
        width: 116
        radius: 8
        color: osd.background
        ListView {
            id: strip
            objectName: "galleryViewerFilmstrip"
            anchors.fill: parent
            anchors.margins: 8
            anchors.rightMargin: 24
            model: osd.images
            spacing: 8
            cacheBuffer: 0
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            delegate: Rectangle {
                id: thumbnail
                objectName: "galleryViewerOsdThumbnail-" + index
                required property int index
                required property string imageIdUrlRole
                required property bool selectedRole
                readonly property int sourceRow: osd.images.mapToSourceRow(index)
                width: strip.width
                height: 64
                radius: 4
                color: "transparent"
                border.width: strip.currentIndex === index || selectedRole ? 2 : 0
                border.color: selectedRole ? osd.viewer.theme.selection
                                          : osd.viewer.theme.cursorBorder
                function request() {
                    if (osd.visible && sourceRow >= 0)
                        osd.session.requestOsdThumbnailAt(sourceRow,
                            Math.ceil(width * osd.viewer.devicePixelRatio),
                            Math.ceil(height * osd.viewer.devicePixelRatio))
                }
                Component.onCompleted: Qt.callLater(request)
                onSourceRowChanged: Qt.callLater(request)
                Connections {
                    target: osd
                    function onVisibleChanged() { thumbnail.request() }
                }
                Image {
                    objectName: "galleryViewerOsdThumbnailImage-" + thumbnail.index
                    anchors.fill: parent
                    anchors.margins: 3
                    source: thumbnail.imageIdUrlRole
                    fillMode: Image.PreserveAspectFit
                    asynchronous: true
                }
                MouseArea {
                    anchors.fill: parent
                    onClicked: {
                        osd.viewer.emitNavigation(thumbnail.sourceRow)
                        osd.viewer.forceActiveFocus()
                    }
                }
            }
        }
        // ZoinGallery's filmstrip uses an image-index slider, not a
        // proportional viewport scrollbar: dragging it navigates images.
        Slider {
            id: imagePosition
            objectName: "galleryViewerFilmstripPosition"
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.margins: 8
            width: 10
            orientation: Qt.Vertical
            rotation: 180
            focusPolicy: Qt.NoFocus
            padding: 0
            from: 0
            to: Math.max(0, strip.count - 1)
            value: Math.max(0, strip.currentIndex)
            stepSize: 1
            snapMode: Slider.SnapAlways
            enabled: strip.count > 1
            onMoved: {
                const row = osd.images.mapToSourceRow(Math.round(value))
                if (row >= 0) osd.viewer.emitNavigation(row)
                osd.viewer.forceActiveFocus()
            }
            handle: Item { }
            background: Rectangle {
                objectName: "galleryViewerFilmstripPositionTrack"
                color: osd.viewer.theme.progressTrack
                radius: 4
                Rectangle {
                    objectName: "galleryViewerFilmstripPositionFill"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: imagePosition.position * parent.height
                    radius: 4
                    color: osd.viewer.theme.progressFill
                }
            }
        }
    }
}
