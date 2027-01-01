pragma ComponentBehavior: Bound
import QtQuick
import ZoinGallery.Native 1.0

Item {
    id: preview
    objectName: "galleryFolderPreview-" + entry.viewIndex
    required property var entry
    readonly property var panelRoot: entry.panelRoot
    readonly property var childModel: {
        // Replacement and row recycling invalidate this binding independently
        // of the delayed ImageFile facade. Lookup uses stable folder identity.
        const revision = entry.visualModel.folderPreviewRevision
        return revision >= 0
            ? panelRoot.controller.directoryPreviewModelForEntry(entry.entryId) : null
    }
    readonly property real dpr: entry.renderDpr
    readonly property real outerSpacing: panelRoot.itemSpacing
    readonly property real contentMargin: entry.cellVerticalInset
    readonly property real folderTopOffset: snap(Math.round(width / 20))
    readonly property color folderColor: entry.visualModel.tintIcon === true
        ? entry.fallbackIconColor : panelRoot.folderPreviewColor
    property int readyImages: 0
    readonly property bool hasUsablePreview: entry.visualModel.folderPreviewState === 2 || readyImages > 0
        || Boolean(childModel && childModel.hasPublishedThumbnails)
    readonly property point sceneOrigin: Qt.point(0, 0)
    function snap(value) { return Math.round(value * dpr) / dpr }
    FontMetrics {
        id: captionMetrics
        font: preview.panelRoot.iconLabelFont
    }

    GallerySceneItem {
        id: content
        sceneVisible: preview.hasUsablePreview
        visible: (preview.entry.masonryMode && nativeCullingAvailable) || sceneVisible
        x: preview.snap(preview.sceneOrigin.x + preview.entry.cellHorizontalInset) - preview.sceneOrigin.x
        y: preview.snap(preview.sceneOrigin.y + preview.entry.effectivePreviewY)
           - preview.sceneOrigin.y
        width: preview.entry.cellContentWidth
        height: Math.max(0, preview.snap(preview.height - y - preview.contentMargin))
        Rectangle {
            id: tab
            objectName: "folderPreviewTab"
            width: preview.snap(Math.min(110, content.width * 0.44))
            height: preview.folderTopOffset + preview.snap(20)
            radius: 4
            color: Qt.rgba(preview.folderColor.r, preview.folderColor.g,
                           preview.folderColor.b, 0.5)
        }
        Rectangle {
            id: frame
            GalleryLayoutDebugZone {
                objectName: "folderPreviewFrameZone"
                visible: preview.entry.debugLayoutZones
                zone: "preview"
            }
            objectName: "folderPreviewFrame"
            y: preview.folderTopOffset
            width: content.width
            height: preview.entry.iconsMode
                    ? Math.max(0, preview.snap(preview.entry.effectivePreviewHeight - y))
                    : Math.max(0, content.height - y - title.height - preview.entry.cellCaptionSpacing)
            radius: 4
            color: Qt.rgba(preview.folderColor.r, preview.folderColor.g,
                           preview.folderColor.b, 1)
        }
        GalleryMotionText {
            motionActive: preview.entry.motionActive
            id: title
            GalleryLayoutDebugZone {
                objectName: "folderPreviewTitleZone"
                visible: preview.entry.debugLayoutZones
            }
            objectName: "folderPreviewTitle"
            // Use tile-relative padding, not another inset inside the folder frame.
            x: preview.snap(preview.sceneOrigin.x + preview.entry.cellHorizontalInset)
               - preview.sceneOrigin.x - content.x
            y: preview.entry.gridMode || preview.entry.iconsMode
               ? preview.snap(preview.sceneOrigin.y + preview.entry.effectivePreviewY
                              + preview.entry.effectivePreviewHeight + preview.entry.cellCaptionSpacing)
                 - preview.sceneOrigin.y - content.y
               : preview.snap(preview.sceneOrigin.y + content.y + content.height
                              - height)
                 - preview.sceneOrigin.y - content.y
            width: preview.entry.cellContentWidth
            height: preview.entry.gridMode
                    ? preview.snap(2 * Math.ceil(captionMetrics.height))
                    : preview.entry.iconsMode
                      ? Math.max(0, Math.floor((preview.entry.height
                          - content.y - y - preview.contentMargin + 0.000001)
                          * preview.dpr) / preview.dpr)
                    : preview.snap(implicitHeight)
            text: preview.entry.folderPreviewRequested
                ? (preview.entry.gridMode || preview.entry.iconsMode
                   ? preview.panelRoot.quickSearchFormatter.styledElidedText(preview.entry.iconLabelText, preview.entry.effectiveDisplayName, preview.entry.entryId)
                   : preview.panelRoot.quickSearchFormatter.styledText(preview.entry.effectiveDisplayName, preview.entry.entryId, 0)) : ""
            textFormat: preview.panelRoot.quickSearchFormatter.matchForEntry(preview.entry.entryId) ? Text.StyledText : Text.PlainText
            color: preview.entry.itemTextColor
            font: preview.entry.gridMode || preview.entry.iconsMode ? preview.panelRoot.iconLabelFont : Qt.application.font
            horizontalAlignment: Text.AlignHCenter
            maximumLineCount: preview.entry.iconsMode ? 4 : 2
            wrapMode: preview.entry.iconsMode ? Text.WrapAnywhere : Text.Wrap
            elide: preview.entry.iconsMode ? Text.ElideNone : Text.ElideRight
            verticalAlignment: Text.AlignTop
        }
        Loader {
            id: gridLoader
            GalleryLayoutDebugZone {
                objectName: "folderPreviewThumbnailsZone"
                visible: preview.entry.debugLayoutZones
                color: "#22cc77ee"
                borderColor: "#aacc77ee"
            }
            objectName: "folderPreviewGridLoader"
            // A restored model can already supply the decoded thumbnails.
            // Incubating its grid would paint an empty folder for one frame.
            // New previews still build asynchronously while the provider runs.
            asynchronous: !preview.childModel || !preview.childModel.hasPublishedThumbnails
            active: preview.entry.folderPreviewRequested && Boolean(preview.childModel)
                && preview.entry.masonryGeometryReady
            x: frame.x + preview.snap(2)
            y: frame.y + preview.snap(2)
            width: Math.max(0, frame.width - preview.snap(2) * 2)
            height: Math.max(0, frame.height - preview.snap(2) * 2)
            sourceComponent: Component {
                GalleryViewportItem {
                    id: children
                    objectName: "folderPreviewGrid"
                    anchors.fill: parent
                    // The contained layout fits each cell inside these bounds.
                    // Keeping an extra clip root in scrolling Masonry tiles
                    // forces global batch rebuilds when their rows are culled.
                    clip: !preview.entry.masonryMode
                    persistSettings: false
                    containedPreview: true
                    animateResizing: false
                    devicePixelRatio: preview.dpr
                    model: preview.childModel
                    spacing: 1
                    targetHeight: height
                    delegate: Component {
                        BrickItem {
                            id: cell
                            property var model
                            property bool masonryGeometryReady: false
                            GalleryThumbnailImage {
                                id: thumbnail
                                objectName: "folderPreviewImage-" + cell.viewIndex
                                property bool countedReady: false
                                function updateReady() {
                                    const ready = visible && status === Image.Ready && width > 0 && height > 0
                                    if (ready === countedReady) return
                                    preview.readyImages += ready ? 1 : -1
                                    countedReady = ready
                                }
                                onStatusChanged: updateReady()
                                onWidthChanged: updateReady()
                                onHeightChanged: updateReady()
                                onVisibleChanged: updateReady()
                                Component.onDestruction: { if (countedReady) --preview.readyImages }
                                anchors.fill: parent
                                source: {
                                    if (!cell.masonryGeometryReady || !cell.model || width <= 0 || height <= 0)
                                        return ""
                                    const url = String(cell.model.imageIdUrl || "")
                                    if (!url.startsWith("image://") || !url.includes("/zg-thumb-"))
                                        return url
                                    const physicalWidth = Math.round(width * preview.dpr)
                                    const physicalHeight = Math.round(height * preview.dpr)
                                    return url + "?folder-rounded=" + physicalWidth + "x" + physicalHeight
                                        + "x" + preview.dpr
                                }
                                fillMode: Image.Stretch
                                cache: preview.entry.masonryMode
                                    && source.toString().startsWith("image://")
                                    && source.toString().indexOf("/zg-thumb-") >= 0
                            }
                        }
                    }
                }
            }
        }
    }
}
